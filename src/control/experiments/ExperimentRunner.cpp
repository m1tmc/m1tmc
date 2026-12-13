// SPDX-License-Identifier: MPL-2.0

#include "control/ExperimentRunner.hpp"

#include "control/EntityAliases.hpp"
#include "control/ExperimentEvents.hpp"
#include "control/ExperimentLibrary.hpp"
#include "control/ProgramOperations.hpp"

#include "capture/CaptureReader.hpp"
#include "control/ExperimentFlow.hpp"
#include "control/ExperimentValue.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"
#ifdef M1TMC_HAS_JAVASCRIPT
#include "scripting/JavaScriptRuntime.hpp"
#endif

#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>

namespace m1tmc {

using boost::asio::io_context;
using boost::system::error_code;
using boost::system::system_error;
using std::expected;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;
using std::unexpected;

#ifdef M1TMC_HAS_JAVASCRIPT
namespace {

constexpr uint64_t JAVASCRIPT_POLL_INTERVAL_MS = 5;

}
#endif

bool ExperimentEventInvocation::eligible_session(const SessionSnapshot& session) const {
    if (block) {
        return session.can_process_spatial_event(block->observation.protocol_generation) && session.identity == block->observation.session;
    }

    if (spatial) {
        return session.can_process_spatial_event(spatial->protocol_generation) && session.identity == spatial->session_identity;
    }

    return packet.protocol_generation && session.can_process_packet_handler(packet.original.context.state, *packet.protocol_generation) &&
        session.identity == packet.session_id;
}

struct ExperimentRunner::State : std::enable_shared_from_this<State> {
    using Phase = ExperimentPhase;

    struct PacketTemplate {
        MinecraftPacket packet;
        PacketDirection direction;
    };

    struct Loop {
        size_t start;
        string name;
        string type;
        nlohmann::json items;
        size_t index = 0;
        size_t bytes = 0;
    };

    struct FunctionFrame {
        const ExperimentFunction* function = nullptr;
        size_t next_step = 0;
        size_t input_bytes = 0;
        ExperimentInputs inputs;
        ExperimentVariables variables;
        std::vector<Loop> loops;
        std::vector<size_t> locals;
        std::map<string, PacketTemplate> templates;
        std::optional<MinecraftPacket> matched_packet;
        PacketContext matched_context{};
        uint64_t matched_sequence = 0;
        ExperimentEvaluation evaluation;
        const nlohmann::json* call = nullptr;
        size_t line = 0;

        size_t retained_bytes() const {
            auto bytes = input_bytes;

            for (const auto& operand : evaluation.completed) {
                bytes += operand.result ? operand.result->dump().size() : operand.result.error().size();
            }

            return bytes;
        }
    };

    size_t root_step() const {
        return callers.empty() ? frame.next_step : callers.front().next_step;
    }

    State(io_context& context, Send send, std::function<void(string)> output, Replace replace, CancelReplacement cancel, Session session, Entity entity, World world, NetworkDelay network_delay, Entities entities)
        : timer(context),
          event_timer(context),
          send(std::move(send)),
          output(std::move(output)),
          replace(std::move(replace)),
          cancel(std::move(cancel)),
          read_session(std::move(session)),
          read_entity(std::move(entity)),
          read_world(std::move(world)),
          network_delay(std::move(network_delay)),
          select_entities(std::move(entities)) {}

    bool active() const {
        return phase == Phase::Running || phase == Phase::AwaitingPacket || phase == Phase::AwaitingReplacement;
    }

    expected<nlohmann::json, string> prepare_event_input(const ExperimentRegion* region_definition, const SessionSnapshot& binding, const ExperimentEventInvocation& event, string_view source, bool metadata = false) const;

    void start_run(uint64_t number, ExperimentScript parsed, std::shared_ptr<ExperimentEventState> retained, nlohmann::json event_input, const ExperimentInputs& supplied = {}, ExperimentStart start = ExperimentStart::Immediate) {
        querying = false;
        draining = false;
        drain_requested = false;
        events.reset();
        handler_line = 0;
        arguments.clear();
        confirmed_writes = 0;
        failed_writes = 0;
        result_values.reset();
        shown_values.reset();
        trace = record_values ? std::make_shared<ExperimentTrace>() : nullptr;
        input_observer = trace
            ? ExperimentInputObserver([this](const auto& path, const auto& expression, const auto& value) { record_expression(path, expression, value); })
            : ExperimentInputObserver{};

        clear_inputs();

        for (const auto& [name, value] : supplied) {
            if (experiment_entity_reference(value)) {
                bound_inputs.emplace(name, value);
            }
        }

        frame.inputs = supplied;

        for (const auto& [key, value] : frame.inputs) {
            frame.input_bytes += key.size() + value.dump().size();
        }

        event_state = std::move(retained);

        if (event_state) {
            if (event_state->values) {
                if (parsed.handlers.empty()) {
                    frame.inputs = *event_state->values;
                } else {
                    for (size_t i = 0; i < parsed.handlers.front().begin; ++i) {
                        const auto key = "state:" + parsed.steps[i].name;
                        frame.inputs.emplace(key, event_state->values->at(key));
                    }
                }
            }

            frame.inputs.emplace(parsed.event_input, std::move(event_input));

            for (const auto& [key, value] : frame.inputs) {
                frame.input_bytes += value.dump().size();
            }
        }

        script = std::move(parsed);
        invocation_end = script.steps.size();

        if (!script.handlers.empty() && !event_state) {
            events = std::make_unique<ExperimentEvents>(script);
            event_state = std::make_shared<ExperimentEventState>();
            invocation_end = script.handlers.front().begin;
            arguments = supplied;
        }

        session = number;

        frame.next_step = 0;
        executed_steps = 0;
        work = {};
        failure_line = 0;
        source_step = 0;
        step_states.assign(script.steps.size(), ExperimentStepState::Pending);
        step_visits.assign(script.steps.size(), 0);
        current_line = 0;

        queued = 0;
        replaced = 0;

        deliveries.clear();
        write_error.clear();
        ++run_id;

        phase = Phase::Running;
        ++generation;
        preparing = start == ExperimentStart::Prepare;
        status = preparing ? "preparing" : "running";

        if (!preparing) {
            activate();
        }
    }

    void activate() {
        preparing = false;
        status = "running";
        schedule(0);

        if (events) {
            poll_events();
        }
    }

    void clear_inputs() {
        const auto stopped_step = root_step();
        frame = {};
        frame.next_step = stopped_step;
        callers.clear();
        pending_event.reset();
        bound_inputs.clear();

        pending_packet_input.reset();
        pending_packet_name.reset();
        pending_input_name.clear();
    }

    void finish_execution(Phase terminal, const string* failure = nullptr) {
        if (operations) {
            operations->stop(terminal != Phase::Completed, events.get());
        }

        preparing = false;
        phase = terminal;

        if (events) {
            event_timer.cancel();
            events->clear();
            arguments.clear();
            spatial_binding.reset();
            block_binding.reset();
        }

        if (terminal == Phase::Failed || terminal == Phase::Stopped || terminal == Phase::TimedOut) {
            if (permission) {
                permission->store(false);
            }

            if (event_state) {
                event_state->invalidate();
            }
            cancel_timer();
        }

        if (failure) {
            record_value("failure", {}, {}, {}, *failure);
        }

        waiting_for_delay = false;
        clear_inputs();
        cancel_javascript();
    }

    void stop() {
        const bool cancel_pending_replacement = phase == Phase::AwaitingReplacement;

        ++generation;
        finish_execution(Phase::Stopped);
        status = "stopped";

        if (cancel_pending_replacement && cancel) {
            const auto cancel_pending = cancel;
            cancel_pending(session);
        }
    }

    const std::vector<ExperimentStep>& steps() const {
        return frame.function ? frame.function->steps : script.steps;
    }

    void enter_function(ExperimentEvaluation::Call call) {
        const auto& name = call.expression->at("invoke").get_ref<const string&>();
        const auto& function = script.functions.at(name);
        ExperimentStep site;
        site.line = current_line;

        if (callers.size() >= MAXIMUM_SCRIPT_CALL_DEPTH) {
            fail(site, "Function calls exceed eight levels.");
            return;
        }

        FunctionFrame callee;
        callee.function = &function;
        callee.input_bytes = frame.retained_bytes();

        size_t index = 0;
        for (const auto& [parameter, type] : function.parameters) {
            auto& argument = call.arguments.at(index++);

            if (!experiment_input_matches(argument, type)) {
                fail(site, name + " expects " + type + " for " + parameter + ".");
                return;
            }

            auto& value = callee.inputs["state:" + parameter];
            value = {{"type", type}, {"value", std::move(argument)}};
            callee.input_bytes += value.dump().size();
        }

        if (callee.input_bytes > MAXIMUM_SCRIPT_INPUT_BYTES) {
            fail(site, "Function arguments and suspended operands exceed the shared 1 MiB value budget.");
            return;
        }

        frame.line = current_line;
        frame.call = call.expression;
        callers.push_back(std::move(frame));
        frame = std::move(callee);
        schedule(0);
    }

    void resume_caller(const ExperimentStep& step, nlohmann::json result) {
        frame = std::move(callers.back());
        callers.pop_back();
        frame.evaluation.completed.push_back({frame.call, std::move(result), true});

        if (frame.retained_bytes() > MAXIMUM_SCRIPT_INPUT_BYTES) {
            fail(step, "Function result exceeds the shared 1 MiB value budget.");
            return;
        }

        current_line = frame.line;
        schedule(0);
    }

    void leave_loop() {
        const auto& loop = frame.loops.back();

        if (!loop.name.empty()) {
            const auto key = "loop:" + loop.name;
            frame.input_bytes -= loop.bytes + frame.inputs.at(key).dump().size();
            frame.inputs.erase(key);
        }

        frame.loops.pop_back();
    }

    void release_locals() {
        while (!frame.locals.empty()) {
            const auto index = frame.locals.back();
            const auto& step = steps()[index];

            if (frame.next_step > index && frame.next_step < step.scope_end) {
                break;
            }

            const auto key = step.action == ExperimentAction::Await ? step.name : "state:" + step.name;
            frame.input_bytes -= frame.inputs.at(key).dump().size();
            frame.inputs.erase(key);
            frame.locals.pop_back();
        }
    }

    ExperimentTraceEntry observe_value(const nlohmann::json& expression, const string& declared) {
        const auto value = evaluate_input(expression);
        const auto type = declared == "auto" && value ? experiment_input_type(*value) : declared;

        if (!value) {
            return preview_value("show_any", {}, type, {}, value.error());
        }

        if (!experiment_input_matches(*value, type)) {
            return preview_value("show_any", {}, type, {}, "Connected value has an incompatible type.");
        }

        return preview_value("show_any", *value, type);
    }

    void show(const ExperimentStep& step) {
        auto entry = observe_value(*step.input, step.field);

        auto values = shown_values ? std::make_shared<ExperimentShownValues>(*shown_values) : std::make_shared<ExperimentShownValues>();
        (*values)[step.line] = std::make_shared<const ExperimentTraceEntry>(entry);
        shown_values = std::move(values);

        if (trace) {
            append_trace(entry);
        }

        if (!entry.error.empty()) {
            fail(step, entry.error);
            return;
        }

        if (emit("Script line " + to_string(step.line) + ": " + entry.value.dump())) {
            schedule(0);
        }
    }

    void execute_next_step() {
        if (!frame.call) {
            release_locals();

            if (!frame.function) {
                source_step = frame.next_step + 1;
                step_states[frame.next_step] = ExperimentStepState::Entered;
                ++step_visits[frame.next_step];
            }

            const auto& step = steps()[frame.next_step++];
            current_line = step.line;

            if (++executed_steps > script.execution_budget) {
                fail(step, "Run exceeds the configured " + to_string(script.execution_budget) + "-step execution budget.");
                return;
            }
        }

        frame.evaluation.cursor = 0;
        frame.call = nullptr;
        const auto& step = steps()[frame.next_step - 1];
        const bool returning = step.action == ExperimentAction::Return;
        execute_step(step);

        if (!returning) {
            frame.evaluation = {};
        }
    }

    void execute_step(const ExperimentStep& step) {
        const auto evaluate_argument = [this](const auto& expression, const string& prefix) {
            if (!input_observer || prefix.empty()) {
                return evaluate_input(expression);
            }

            return evaluate_input(expression, [&](const string& path, const auto& input, const auto& value) {
                input_observer(prefix + path, input, value);
            });
        };

        switch (step.action) {
            case ExperimentAction::Insert:
            case ExperimentAction::Webhook: {
                const auto result = operations->output(step, evaluate_argument);

                if (!result) {
                    fail(step, result.error());
                    return;
                }

                record_value("output", *result, "string");
                schedule(0);
                return;
            }
            case ExperimentAction::Query:
                operations->storage->query(step.expression, step.maximum_items, step.line);
                querying = true;
                schedule(1);
                return;
            case ExperimentAction::Temporal: {
                auto value = operations->observe(step, evaluate_argument);
                store_value(step, std::move(value));
                return;
            }
            case ExperimentAction::Break:
            case ExperimentAction::Continue: {
                const auto end = steps()[step.jump].jump;

                if (step.action == ExperimentAction::Break) {
                    leave_loop();
                    skip_to(end);
                } else {
                    skip_to(end - 1);
                }

                schedule(0);
                return;
            }
            case ExperimentAction::Return: {
                auto value = evaluate_input(*step.input);

                if (!value || !experiment_input_matches(*value, frame.function->result)) {
                    fail(step, value ? "Function returned the wrong type." : value.error());
                    return;
                }

                resume_caller(step, std::move(*value));
                return;
            }
            case ExperimentAction::Show:
                show(step);
                return;
            case ExperimentAction::NetworkDelay:
                configure_network_delay(step);
                return;
            case ExperimentAction::While:
                begin_while(step);
                return;
            case ExperimentAction::EndWhile:
                frame.next_step = step.jump;
                schedule(0);
                return;
            case ExperimentAction::Repeat:
                frame.loops.push_back({frame.next_step - 1, {}, {}, {}});
                schedule(0);
                return;
            case ExperimentAction::ForEach:
                begin_loop(step);
                return;
            case ExperimentAction::EndForEach:
                end_loop(step);
                return;
            case ExperimentAction::Store:
                store_variable(step);
                return;
            case ExperimentAction::JavaScript:
                call_javascript(step);
                return;
            case ExperimentAction::Send:
                send_packet(step);
                return;
            case ExperimentAction::Packet:
                declare_packet(step);
                return;
            case ExperimentAction::Set:
            case ExperimentAction::SetValue:
                edit_template(step);
                return;
            case ExperimentAction::Capture:
            case ExperimentAction::Let:
                assign_variable(step);
                return;
            case ExperimentAction::If:
                choose_branch(step);
                return;
            case ExperimentAction::Else:
                skip_to(step.jump);
                schedule(0);
                return;
            case ExperimentAction::Replace:
                replace_next(step);
                return;
            case ExperimentAction::CapturePacket:
                capture_packet(step);
                return;
            case ExperimentAction::Wait:
                waiting_for_delay = true;
                schedule(step.wait_ms);
                return;
            case ExperimentAction::Await:
                await_packet(step);
                return;
        }
    }

    void advance_ready() {
        if (permission && !permission->load()) {
            stop();
            return;
        }

        if (operations && operations->storage) {
            const auto view = operations->storage->status();
            if (!view.failure.empty()) {
                ExperimentStep step;
                step.line = view.line ? view.line : current_line;
                fail(step, view.failure);
                return;
            }

            if (!view.ready) {
                schedule(2);
                return;
            }
        }

        waiting_for_delay = false;
        const ExperimentStep empty;
        const auto& previous = frame.next_step ? steps()[frame.next_step - 1] : empty;

        if (event_state && !event_state->available()) {
            fail(previous, "Packet event subscription was invalidated. No later steps or state commits will run.", false);
            return;
        }

        if (!current_session()) {
            fail(previous, "Workflow session or protocol generation changed, or the bound target lifetime ended. No later steps will run", false);
            return;
        }

        if (draining) {
            if (operations->pending()) {
                schedule(5);
            } else {
                finish_execution(Phase::Completed);
                status = "completed";
                emit("Program evaluation completed. Check storage and HTTP outcomes separately.");
            }
            return;
        }

        if (querying) {
            auto result = operations->storage->take_result();

            if (!result) {
                schedule(2);
                return;
            }

            querying = false;
            store_value(previous, std::move(*result));
            return;
        }

        if (!retain_matched_input()) {
            return;
        }
#ifdef M1TMC_HAS_JAVASCRIPT
        if (pending_javascript.valid()) {
            resume_javascript();
            return;
        }
#endif

        if (!frame.function && pending_event) {
            accept_event();
            return;
        }

        if (!frame.function && events && frame.next_step == invocation_end && !frame.call) {
            finish_invocation();
            return;
        }

        if (frame.next_step == steps().size() && !frame.call) {
            if (frame.function) {
                fail(previous, "Function did not return a value.");
                return;
            }

            complete_execution();
            return;
        }
#ifdef M1TMC_HAS_JAVASCRIPT
        if (!frame.call && steps()[frame.next_step].action == ExperimentAction::JavaScript && javascript_used) {
            const auto& next = steps()[frame.next_step];
            if (!javascript->snapshot().stopped) {
                schedule(JAVASCRIPT_POLL_INTERVAL_MS);
                return;
            }

            const auto started = prepare_javascript();

            if (!started) {
                fail(next, "JavaScript startup failed: " + started.error());
                return;
            }
        }
#endif

        execute_next_step();
    }

    ExperimentTraceEntry preview_value(const string& kind, const nlohmann::json& value, const string& type, const string& path = {}, const string& error = {}) {
        auto entry = ExperimentTraceEntry::preview(value, type, error);
        entry.line = current_line;
        entry.step = executed_steps;
        entry.kind = kind;
        entry.path = path;
        entry.loops = nlohmann::json::array();

        for (const auto& loop : frame.loops) {
            nlohmann::json context{{"line", steps()[loop.start].line}};

            context[loop.name.empty() ? "bodiesEntered" : "index"] = loop.index;
            entry.loops.push_back(std::move(context));
        }

        return entry;
    }

    void append_trace(ExperimentTraceEntry entry) {
        if (trace.use_count() > 1) {
            trace = std::make_shared<ExperimentTrace>(*trace);
        }

        trace->append(std::move(entry));
    }

    void record_value(const string& kind, const nlohmann::json& value, const string& type, const string& path = {}, const string& error = {}) {
        if (trace) {
            append_trace(preview_value(kind, value, type, path, error));
        }
    }

    void record_expression(const string& path, const nlohmann::json& expression, const expected<nlohmann::json, string>& value) {
        string type;
        if (expression.contains("operation")) {
            if (const auto* operation = experiment_library_operation(expression.at("operation").get_ref<const string&>())) {
                type = operation->result;
            }
        } else if (expression.contains("invoke")) {
            type = script.functions.at(expression.at("invoke").get_ref<const string&>()).result;
        }

        if (type.empty() && expression.contains("type") && expression.at("type").is_string()) {
            type = expression.at("type").get<string>();
            if (expression.contains("collection") && expression.contains("valueType")) {
                const auto output = experiment_collection_type(expression.at("collection").get<string>(), type, expression.at("valueType").get<string>());
                type = output ? *output : "auto";
            }
        }

        if (expression.is_array() || expression.contains("list")) {
            type = "list";
        } else if ((type.empty() || type == "auto") && value) {
            type = experiment_input_type(*value);
        }

        if (value) {
            record_value("expression", *value, type, path);
        } else {
            record_value("expression", {}, type, path, value.error());
        }
    }

    expected<void, string> retain_reference(const nlohmann::json& reference) {
        const bool retained = std::ranges::any_of(bound_inputs, [&](const auto& item) { return item.second == reference; });

        if (!retained) {
            if (bound_inputs.size() >= MAXIMUM_COLLECTION_ENTRIES) {
                return unexpected("Live entity reference tracking exceeds the 1024-target run limit.");
            }

            bound_inputs.emplace("resolved:" + to_string(bound_inputs.size()), reference);
        }

        return {};
    }

    std::expected<nlohmann::json, string> evaluate_input(const nlohmann::json& expression, const ExperimentInputObserver& observer = {}) {
        work.permission = permission;

        return evaluate_experiment_input(
            expression, frame.variables, false, frame.inputs, observer ? observer : input_observer, [this](const nlohmann::json& reference) -> std::expected<nlohmann::json, string> {
                const bool can_observe_entities = binding && ((spatial_binding || block_binding)
                    ? binding->can_observe_entities()
                    : binding->state == ProtocolState::Play && binding->ready && binding->encrypted && binding->inspecting);

                if (!can_observe_entities || !current_session() || !read_entity) {
                    return unexpected("Live entity state requires a current Play connection and entity tracking.");
                }

                if (reference.at("kind") != "entity_reference") {
                    return resolve_entity(reference);
                }

                if (reference["session"] != binding->identity || reference["protocolGeneration"] != to_string(binding->protocol_generation)) {
                    return unexpected("Entity reference belongs to another connection or protocol generation. Choose its original connection or select a current entity in World.");
                }

                const auto entity = read_entity(session, reference["entityId"].get<std::int32_t>());

                if (!entity ||
                    reference["entityId"] != entity->id ||
                    reference["lifetime"] != to_string(entity->generation) ||
                    reference["world"] != to_string(entity->world) ||
                    entity->protocol != binding->protocol ||
                    (reference["localPlayer"] == true && !entity->local_player)) {
                    return unexpected("Entity reference is unavailable or its world/lifetime changed. Select a current entity in World.");
                }

                auto value = experiment_entity_value(*entity);

                if (value) {
                    if (const auto retained = retain_reference(reference); !retained) {
                        return unexpected(retained.error());
                    }

                    (*value)["session"] = binding->identity;
                    (*value)["protocolGeneration"] = to_string(binding->protocol_generation);
                }

                return value;
            },
            {}, script.functions.empty() ? nullptr : &frame.evaluation, &work);
    }

    expected<nlohmann::json, string> resolve_entity(const nlohmann::json& selector) {
        using nlohmann::json;

        if (!select_entities) {
            return unexpected("Entity selection is unavailable.");
        }

        string scope;
        string filter;
        std::optional<string> uuid;

        if (selector.at("kind") == "entity_selector") {
            if (!selector.value("server", json{}).is_string() || !selector.value("uuid", json{}).is_string()) {
                return unexpected("Malformed persistent selector.");
            }

            scope = selector.at("server").get<string>();
            uuid = canonical_entity_uuid(selector.at("uuid").get<string>());

            if (scope.empty() || !uuid) {
                return unexpected("A persistent selector needs a server and UUID.");
            }

            filter = "uuid:" + *uuid;
        } else {
            if (!selector.value("filter", json{}).is_string()) {
                return unexpected("Malformed dynamic selector.");
            }

            filter = selector.at("filter").get<string>();

            if (filter.empty() || filter.size() > 256) {
                return unexpected("Invalid entity filter.");
            }
        }

        const auto view = select_entities(session, filter, scope);

        if (!view.enabled || view.session != binding->identity || view.protocol_generation != binding->protocol_generation || !view.matches) {
            return unexpected("Entity unavailable in current observations for this server.");
        }

        if (view.matches != 1 || view.entries.size() != 1) {
            return unexpected("Ambiguous entity selector. Choose a more specific target.");
        }

        const auto& entity = view.entries.front();

        if ((uuid && entity.uuid != uuid) || entity.protocol != binding->protocol ||
            (entity.state != EntityState::Spawned && entity.state != EntityState::ReferenceOnly)) {
            return unexpected("Entity unavailable in current observations.");
        }

        json reference{
            {"kind", "entity_reference"},
            {"entityId", entity.id},
            {"localPlayer", entity.local_player},
            {"session", binding->identity},
            {"protocolGeneration", to_string(binding->protocol_generation)},
            {"world", to_string(entity.world)},
            {"lifetime", to_string(entity.generation)}
        };

        if (!experiment_entity_reference(reference)) {
            return unexpected("The observation has no reliable entity lifetime.");
        }

        if (const auto retained = retain_reference(reference); !retained) {
            return unexpected(retained.error());
        }

        return reference;
    }

    bool eligible_bound_session(const SessionSnapshot& current) const {
        if (events) {
            if (current.can_process_packet_handler(binding->state, binding->protocol_generation)) {
                return binding->state == current.state || !events->idle;
            }

            return current.can_process_spatial_event(binding->protocol_generation) && experiment_accepts_observation_session(script);
        }

        if (spatial_binding || block_binding) {
            return current.can_process_spatial_event(binding->protocol_generation);
        }

        if (event_state) {
            return current.can_process_packet_handler(binding->state, binding->protocol_generation);
        }

        return current.ready && current.encrypted && current.state == ProtocolState::Play;
    }

    bool current_session() const {
        if (!binding) {
            return true;
        }

        const auto current = read_session(session);

        if (!current ||
            current->number != binding->number ||
            current->identity != binding->identity ||
            current->protocol != binding->protocol ||
            (!event_state && current->protocol_generation != binding->protocol_generation) ||
            !eligible_bound_session(*current)) {
            return false;
        }

        for (const auto& [name, reference] : bound_inputs) {
            const auto entity = read_entity ? read_entity(session, reference["entityId"].get<std::int32_t>()) : std::nullopt;

            if (!entity ||
                !binding->inspecting ||
                reference["session"] != binding->identity ||
                reference["protocolGeneration"] != to_string(binding->protocol_generation) ||
                reference["entityId"] != entity->id ||
                reference["lifetime"] != to_string(entity->generation) ||
                reference["world"] != to_string(entity->world) ||
                entity->protocol != binding->protocol ||
                (reference["localPlayer"] == true && !entity->local_player) ||
                (entity->state != EntityState::Spawned && entity->state != EntityState::ReferenceOnly)) {
                return false;
            }
        }

        if (block_binding) {
            const auto world = read_world ? read_world(session) : nullptr;

            if (!world || !current_world_block_observation(*world, block_binding->observation, block_binding->change)) {
                return false;
            }
        }

        if (spatial_binding) {
            const auto entity = read_entity ? read_entity(session, spatial_binding->entity.id) : std::nullopt;

            if (!entity ||
                entity->generation != spatial_binding->entity.lifetime ||
                entity->world != spatial_binding->world ||
                (entity->state != EntityState::Spawned && entity->state != EntityState::ReferenceOnly) ||
                !entity->position_issue.empty()) {
                return false;
            }
        }

        return true;
    }

    bool emit(string line) {
        const uint64_t emitting_generation = generation;
        const auto write_output = output;

        if (write_output) {
            write_output(std::move(line));
        }

        return generation == emitting_generation;
    }

    void cancel_timer() {
        try {
            timer.cancel();
        } catch (const system_error&) {
        }
    }

    void session_closed(uint64_t number) {
        if (number != session) {
            return;
        }

        if (!active()) {
            if (event_state) {
                event_state->invalidate();
            }
            return;
        }

        ++generation;
        finish_execution(Phase::Failed);
        status = "failed: session closed";
        emit("Script session closed. No later steps will run; previously queued sends are not undone.");
    }

    void schedule(uint64_t milliseconds) {
        if (phase != Phase::Running) {
            return;
        }

        const auto resume = [self = shared_from_this(), generation = generation](const error_code& error) {
            if (error ||
                self->phase != Phase::Running ||
                generation != self->generation) {
                return;
            }

            self->dispatch_callback([&] {
                try {
                    self->advance_ready();
                } catch (ExperimentEvaluation::Call& call) {
                    self->enter_function(std::move(call));
                }
            });
        };

        if (milliseconds == 0) {
            boost::asio::post(timer.get_executor(), [resume] { resume({}); });
            return;
        }

        timer.expires_after(std::chrono::milliseconds(milliseconds));
        timer.async_wait(resume);
    }

    size_t template_bytes() const {
        size_t total = 0;

        for (const auto& caller : callers) {
            for (const auto& [name, target] : caller.templates) {
                total += target.packet.payload.size();
            }
        }

        for (const auto& [name, target] : frame.templates) {
            total += target.packet.payload.size();
        }

        return total;
    }

    void fail(const ExperimentStep& step, const string& reason, bool operation_failure = true) {
        if (permission && !permission->load()) {
            stop();
            return;
        }

        if (!failure_line) {
            failure_line = operation_failure ? step.line : 0;
        }
        finish_execution(Phase::Failed, &reason);
        status = "failed at line " + to_string(step.line) + ": " + reason;

        emit("Script " + status + ". Previously queued sends and staged replacements are not undone.");
    }

    void timeout() {
        failure_line = current_line;
        finish_execution(Phase::TimedOut);
        status = "timed out at line " + to_string(current_line);

        emit("Script " + status + ". No later steps will run.");
    }

    void observe(uint64_t number, const PlayPacketEvent& event) {
        if (events && active() && !preparing && !draining && !drain_requested && binding && number == session && event.session_id == binding->identity &&
            event.protocol_generation == binding->protocol_generation && event.original.context.protocol_version == binding->protocol &&
            event.original.context.state == binding->state) {
            events->observe(event);
            wake_events();
        }

        if (number == session && event.delivery) {
            const auto found = deliveries.find(event.delivery->send_sequence);
            if (found != deliveries.end() && !found->second.has_value()) {
                found->second = event.delivery->written;
                if (!event.delivery->written) {
                    write_error = event.delivery->error.substr(0, 512);
                }

                if (events) {
                    if (event.delivery->written) {
                        ++confirmed_writes;
                    } else {
                        ++failed_writes;
                    }

                    deliveries.erase(found);

                    if (failed_writes && active()) {
                        ExperimentStep step;
                        step.line = current_line;
                        fail(step, "A queued script packet failed to write. " + write_error);
                        return;
                    }
                }
            }
        }

        if (phase != Phase::AwaitingPacket ||
            number != session ||
            event.injected ||
            event.delivery ||
            event.interception ||
            event.decode_error) {
            return;
        }

        if (std::chrono::steady_clock::now() >= deadline) {
            cancel_timer();
            timeout();
            return;
        }

        const auto& step = steps()[frame.next_step - 1];

        const auto& original = event.original;

        if ((!step.name.empty() || (frame.function && binding)) &&
            (event.origin != PlayPacketOrigin::Received || !binding || event.session_id != binding->identity ||
                event.protocol_generation != binding->protocol_generation)) {
            return;
        }

        if (original.context.protocol_version != script.protocol_version ||
            original.context.state != ProtocolState::Play ||
            original.context.direction != step.direction ||
            original.identifier != step.packet.identifier) {
            return;
        }

        if (!step.condition.empty()) {
            const auto matched = matches_packet_field_condition({original.identifier, original.payload}, original.context, step.condition);
            if (!matched || !*matched) {
                return;
            }
        }

        frame.matched_packet.reset();

        if (original.payload.size() <= MAXIMUM_SCRIPT_BYTES) {
            frame.matched_packet = MinecraftPacket{original.identifier, original.payload};
        }

        if (!step.name.empty()) {
            if (!frame.matched_packet ||
                event.session_id.size() > 512 ||
                (original.name && original.name->size() > 256)) {
                fail(step, "Packet input exceeds its bounded payload or identity limits.");
                return;
            }

            pending_packet_input.emplace();
            pending_packet_input->session_id = event.session_id;
            pending_packet_input->original.context = original.context;
            pending_packet_input->original.identifier = original.identifier;
            pending_packet_input->sequence = event.sequence;
            pending_packet_input->timestamp_unix_us = event.timestamp_unix_us;
            pending_packet_input->elapsed_us = event.elapsed_us;
            pending_packet_input->dropped_events_before = event.dropped_events_before;
            pending_packet_input->origin = event.origin;
            pending_packet_input->protocol_generation = event.protocol_generation;
            pending_packet_name = original.name ? std::optional<string>{*original.name} : std::nullopt;
            pending_input_name = step.name;
        }

        frame.matched_context = original.context;
        frame.matched_sequence = event.sequence;

        phase = Phase::Running;
        cancel_timer();
        status = "running";

        if (emit("Script line " + to_string(step.line) + ": matched original packet sequence " + to_string(event.sequence) + ".")) {
            schedule(0);
        }
    }

    void await_packet(const ExperimentStep& step) {
        frame.matched_packet.reset();
        phase = Phase::AwaitingPacket;
        status = "waiting at line " + to_string(step.line);
        deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(*step.await_ms);

        timer.expires_at(deadline);

        timer.async_wait([self = shared_from_this(), generation = generation, sequence = executed_steps](const error_code& error) {
            if (error ||
                self->phase != Phase::AwaitingPacket ||
                generation != self->generation ||
                sequence != self->executed_steps) {
                return;
            }

            self->dispatch_callback([&] { self->timeout(); });
        });

        emit("Script " + status + ": awaiting a future original packet for up to " + to_string(*step.await_ms) + " ms.");
    }

    void replacement_finished(expected<uint64_t, string> result, uint64_t armed_generation, size_t armed_step) {
        if (phase != Phase::AwaitingReplacement || generation != armed_generation || executed_steps != armed_step) {
            return;
        }

        if (permission && !permission->load()) {
            stop();
            return;
        }

        const auto& step = steps()[frame.next_step - 1];

        if (!current_session()) {
            cancel(session);
            fail(step, "Replacement session or protocol generation changed.", false);
            return;
        }

        if (!result) {
            fail(step, result.error());
            return;
        }

        ++replaced;

        if (step.input && step.input->value("continuous", false)) {
            status = "interception armed: " + to_string(replaced) + " decisions staged; socket writes and acceptance unconfirmed";
            return;
        }

        phase = Phase::Running;
        cancel_timer();
        status = "running";

        if (emit("Script line " + to_string(step.line) + ": forwarding decision staged for packet " + to_string(*result) + ". Socket write and Minecraft acceptance are not confirmed.")) {
            schedule(SCRIPT_SEND_SPACING_MS);
        }
    }

    void replacement_timeout(uint64_t armed_generation, size_t armed_step) {
        if (phase != Phase::AwaitingReplacement || generation != armed_generation || executed_steps != armed_step) {
            return;
        }

        phase = Phase::Running;

        const auto step = steps()[frame.next_step - 1];
        const auto cancel_pending = cancel;
        cancel_pending(session);

        if (generation == armed_generation && executed_steps == armed_step && phase == Phase::Running) {
            fail(step, "Replacement timed out; rule disarmed.");
        }
    }

    void replace_next(const ExperimentStep& step) {
        if (!replace || !cancel) {
            fail(step, "Replacement control is unavailable.");
            return;
        }

        PacketReplacementRequest request{step.packet};
        PacketDirection direction = step.direction;

        if (step.input) {
            request.rule = *parse_packet_replacement_rule(*step.input);
        } else {
            const auto& target = frame.templates.at(step.name);
            request.packet = target.packet;
            direction = target.direction;
        }

        if (!permission) {
            permission = std::make_shared<std::atomic<bool>>(true);
        }

        phase = Phase::AwaitingReplacement;
        status = "waiting for replacement at line " + to_string(step.line);

        const uint64_t armed_generation = generation;
        const size_t armed_step = executed_steps;
        const auto replace_packet = replace;
        const auto armed = replace_packet(
            session, request, direction, step.wait_ms,
            [weak = weak_from_this(), armed_generation, armed_step](expected<uint64_t, string> result) {
                if (const auto self = weak.lock()) {
                    self->dispatch_callback([&] { self->replacement_finished(std::move(result), armed_generation, armed_step); });
                }
            },
            permission);

        if (generation != armed_generation ||
            executed_steps != armed_step ||
            phase == Phase::Stopped ||
            phase == Phase::Failed) {
            return;
        }

        if (!armed) {
            fail(step, armed.error());
            return;
        }

        if (phase != Phase::AwaitingReplacement || generation != armed_generation || executed_steps != armed_step) {
            return;
        }

        if (request.rule && request.rule->continuous) {
            status = "continuous interception armed; Stop disarms future decisions";

            emit("Script " + status + ". No socket writes or destination acceptance confirmed.");
            return;
        }

        timer.expires_after(std::chrono::milliseconds(step.wait_ms));

        timer.async_wait([self = shared_from_this(), armed_generation, armed_step](const error_code& error) {
            if (!error) {
                self->dispatch_callback([&] { self->replacement_timeout(armed_generation, armed_step); });
            }
        });

        emit("Script " + status + ". Matching uses the outgoing packet before interception.");
    }

    void mark_skipped(size_t begin, size_t end) {
        if (frame.function) {
            return;
        }

        for (size_t index = begin; index < end; ++index) {
            if (step_states[index] != ExperimentStepState::Entered) {
                step_states[index] = ExperimentStepState::Skipped;
            }
        }
    }

    void skip_to(size_t target) {
        mark_skipped(frame.next_step, target);
        frame.next_step = target;
    }

    expected<bool, string> input_condition(const nlohmann::json& expression) {
        const auto result = evaluate_input(expression);

        if (!result) {
            return unexpected(result.error());
        }

        if (!result->is_boolean()) {
            return unexpected("Condition input must be boolean.");
        }

        return result->get<bool>();
    }

    expected<nlohmann::json, string> input_number(const nlohmann::json& expression) {
        const auto result = evaluate_input(expression);

        if (!result) {
            return unexpected(result.error());
        }

        if (!result->is_number()) {
            return unexpected("Value input must be numeric.");
        }

        return result;
    }

    void choose_branch(const ExperimentStep& step) {
        const auto result = input_condition(*step.input);

        if (!result) {
            fail(step, result.error());
            return;
        }

        record_value("condition", *result, "boolean");

        if (!*result) {
            skip_to(step.jump);
        } else if (step.jump && steps()[step.jump - 1].action == ExperimentAction::Else) {
            mark_skipped(step.jump, steps()[step.jump - 1].jump);
        }

        if (frame.function || emit("Script line " + to_string(step.line) + ": condition " + (*result ? "true" : "false") + ".")) {
            schedule(0);
        }
    }

    void declare_packet(const ExperimentStep& step) {
        if (template_bytes() + step.packet.payload.size() > MAXIMUM_SCRIPT_BYTES) {
            fail(step, "Template payload budget exceeded.");
            return;
        }

        frame.templates[step.name] = {step.packet, step.direction};

        schedule(0);
    }

    void capture_packet(const ExperimentStep& step) {
        if (!frame.matched_packet) {
            fail(step, "No matched packet within the capture limit.");
            return;
        }

        if (frame.matched_packet->payload.size() > MAXIMUM_SCRIPT_PACKET_BYTES) {
            fail(step, "Captured template exceeds 4 KiB.");
            return;
        }

        size_t total = template_bytes() + frame.matched_packet->payload.size();

        if (frame.templates.contains(step.name)) {
            total -= frame.templates.at(step.name).packet.payload.size();
        }

        if (total > MAXIMUM_SCRIPT_BYTES) {
            fail(step, "Template payload budget exceeded.");
            return;
        }

        frame.templates[step.name] = {*frame.matched_packet, frame.matched_context.direction};

        if (emit("Script line " + to_string(step.line) + ": template " + step.name + " captured original packet " + to_string(frame.matched_sequence) + ", " + to_string(frame.matched_packet->payload.size()) + " payload bytes. Nothing sent.")) {
            schedule(0);
        }
    }

    expected<nlohmann::json, string> variable_value(const ExperimentStep& step) {
        if (step.action == ExperimentAction::Let) {
            return input_number(*step.input);
        }

        if (!frame.matched_packet) {
            return unexpected("No matched packet within the 64 KiB capture limit.");
        }

        return capture_experiment_value(*frame.matched_packet, frame.matched_context, step.expression.empty() ? step.field : step.expression);
    }

    expected<void, string> retain_input(const string& key, nlohmann::json value) {
        const auto previous = frame.inputs.find(key);
        const size_t old_size = previous == frame.inputs.end() ? 0 : previous->second.dump().size();
        const size_t size = value.dump().size();

        if (frame.input_bytes - old_size + size > MAXIMUM_SCRIPT_INPUT_BYTES) {
            return unexpected("Run inputs exceed their shared 1 MiB retained value budget.");
        }

        frame.input_bytes = frame.input_bytes - old_size + size;
        frame.inputs[key] = std::move(value);

        return {};
    }

    void observe_values() {
        if (script.observations.empty()) {
            return;
        }

        auto values = shown_values ? std::make_shared<ExperimentShownValues>(*shown_values) : std::make_shared<ExperimentShownValues>();
        const auto previous_line = current_line;

        for (const auto& [line, observation] : script.observations) {
            current_line = line;

            const auto& [declared, expression] = observation;

            auto entry = observe_value(expression, declared);

            if (trace) {
                append_trace(entry);
            }

            (*values)[line] = std::make_shared<const ExperimentTraceEntry>(std::move(entry));
        }

        current_line = previous_line;
        shown_values = std::move(values);
    }

    void store_variable(const ExperimentStep& step) {
        if (step.initialize && frame.inputs.contains("state:" + step.name)) {
            record_value("kept variable " + step.name, frame.inputs.at("state:" + step.name).at("value"), step.field);

            schedule(0);
            return;
        }

        auto value = evaluate_input(*step.input);

        if (!value || (step.field != "auto" && !experiment_input_matches(*value, step.field))) {
            fail(step, value ? "Run variable input differs from its declared type." : value.error());
            return;
        }

        store_value(step, std::move(*value));
    }

    void store_value(const ExperimentStep& step, nlohmann::json result) {
        const auto key = "state:" + step.name;

        if (step.field == "auto" && frame.inputs.contains(key)) {
            const auto previous_type = experiment_input_type(frame.inputs.at(key).at("value"));

            if (previous_type != experiment_input_type(result)) {
                fail(step, "Assignment cannot change the variable type.");
                return;
            }
        }

        const auto retained = retain_input(key, {{"type", step.field}, {"value", std::move(result)}});

        if (!retained) {
            fail(step, retained.error());
            return;
        }

        if (step.scope_end) {
            frame.locals.push_back(frame.next_step - 1);
        }

        record_value("assigned " + step.name, frame.inputs.at("state:" + step.name).at("value"), step.field);

        schedule(0);
    }

    bool bind_iteration(const Loop& loop) {
        const auto retained = retain_input("loop:" + loop.name, {{"type", loop.type}, {"item", loop.items[loop.index]}, {"index", loop.index}});

        if (!retained) {
            fail(steps()[loop.start], retained.error());
            return false;
        }

        record_value("iteration", frame.inputs.at("loop:" + loop.name), "object");

        return true;
    }

    void begin_loop(const ExperimentStep& step) {
        auto items = evaluate_input(*step.input);

        if (!items || !experiment_input_matches(*items, "list")) {
            fail(step, items ? "For each requires a list." : items.error());
            return;
        }

        if (items->size() > step.maximum_items) {
            fail(step, "For each list exceeds its configured item limit. No loop body executed.");
            return;
        }

        if (step.field != "auto" && std::any_of(items->begin(), items->end(), [&](const auto& item) { return !experiment_input_matches(item, step.field); })) {
            fail(step, "For each list contains an incompatible element. No loop body executed.");
            return;
        }

        if (items->empty()) {
            skip_to(step.jump);

            schedule(0);
            return;
        }

        const auto bytes = items->dump().size();

        if (bytes > MAXIMUM_SCRIPT_INPUT_BYTES - frame.input_bytes) {
            fail(step, "For each snapshot exceeds the shared 1 MiB retained value budget.");
            return;
        }

        frame.input_bytes += bytes;
        frame.loops.push_back({frame.next_step - 1, step.name, step.field, std::move(*items), 0, bytes});

        if (bind_iteration(frame.loops.back())) {
            schedule(0);
        }
    }

    void begin_while(const ExperimentStep& step) {
        const auto result = input_condition(*step.input);

        if (!result) {
            fail(step, result.error());
            return;
        }

        record_value("condition", *result, "boolean");

        const auto start = frame.next_step - 1;

        const bool entered = !frame.loops.empty() && frame.loops.back().start == start;

        if (!*result) {
            if (entered) {
                frame.loops.pop_back();
            }
            skip_to(step.jump);
        } else {
            if (!entered) {
                frame.loops.push_back({start, {}, {}, {}, 0, 0});
            }

            if (frame.loops.back().index == step.maximum_items) {
                fail(step, "While condition remains true after its iteration ceiling. No later steps will run.");
                return;
            }

            ++frame.loops.back().index;
        }

        schedule(0);
    }

    void end_loop(const ExperimentStep& step) {
        auto& loop = frame.loops.back();
        const auto& start = steps()[loop.start];
        const bool repeat = start.action == ExperimentAction::Repeat;
        const auto count = repeat ? start.maximum_items : loop.items.size();

        if (++loop.index < count) {
            if (repeat || bind_iteration(loop)) {
                frame.next_step = step.jump;
                schedule(0);
            }
            return;
        }

        leave_loop();
        schedule(0);
    }

    void assign_variable(const ExperimentStep& step) {
        const auto value = variable_value(step);

        if (!value) {
            fail(step, value.error());
            return;
        }

        if (step.action == ExperimentAction::Capture && !step.expression.empty()) {
            store_value(step, *value);
            return;
        }

        frame.variables[step.name] = *value;

        record_value("assigned " + step.name, *value, "number");

        if (emit("Script line " + to_string(step.line) + ": " + step.name + "=" + experiment_number_text(*value))) {
            schedule(0);
        }
    }

    void edit_template(const ExperimentStep& step) {
        auto& target = frame.templates.at(step.name);
        string expression = step.expression;

        if (step.action == ExperimentAction::SetValue) {
            const auto value = input_number(*step.input);

            if (!value) {
                fail(step, value.error());
                return;
            }

            expression = step.field + "=" + experiment_number_text(*value);
        }

        const PacketContext context{script.protocol_version, ProtocolState::Play, target.direction};
        const auto edited = edit_packet_field(target.packet, context, expression);

        if (!edited) {
            fail(step, edited.error());
            return;
        }

        const size_t total = template_bytes() - target.packet.payload.size() + edited->size();

        if (edited->size() > MAXIMUM_SCRIPT_PACKET_BYTES || total > MAXIMUM_SCRIPT_BYTES) {
            fail(step, "Template payload budget exceeded.");
            return;
        }

        if (!validate_play_packet({target.packet.identifier, *edited}, context)) {
            fail(step, "Known packet payload failed validation.");
            return;
        }

        target.packet.payload = *edited;

        schedule(0);
    }

    void send_packet(const ExperimentStep& step) {
        MinecraftPacket packet = step.packet;
        PacketDirection direction = step.direction;

        if (!step.name.empty()) {
            const auto& target = frame.templates.at(step.name);
            packet = target.packet;
            direction = target.direction;
        }

        if (events && deliveries.size() >= 64) {
            fail(step, "Waiting for confirmation of 64 earlier sends. No additional packet was queued.");
            return;
        }

        const uint64_t sending_generation = generation;
        const auto enqueue = send;
        const auto result = enqueue(session, packet, direction);

        if (generation != sending_generation || phase != Phase::Running) {
            return;
        }

        if (!result) {
            fail(step, result.error());
            return;
        }

        ++queued;
        deliveries.emplace(*result, std::nullopt);

        if (emit("Script line " + to_string(step.line) + ": send " + to_string(*result) + " queued for session " + to_string(session) + ". Minecraft acceptance is not confirmed.")) {
            schedule(SCRIPT_SEND_SPACING_MS);
        }
    }

    void cancel_javascript() {
#ifdef M1TMC_HAS_JAVASCRIPT
        pending_javascript = {};

        if (javascript) {
            javascript->cancel();
        }
#endif
    }

#ifdef M1TMC_HAS_JAVASCRIPT
    expected<void, string> prepare_javascript() {
        if (javascript && !javascript->snapshot().stopped) {
            return unexpected("Previous JavaScript worker is stopping. Try again after cleanup.");
        }

        JavaScriptLimits limits;
        limits.call_timeout = std::chrono::milliseconds(SCRIPT_JAVASCRIPT_TIMEOUT_MS);
        javascript = std::make_unique<JavaScriptRuntime>(limits);
        javascript_used = false;

        const auto started = javascript->start();

        if (!started) {
            javascript.reset();
        }

        return started;
    }
#endif

    void call_javascript(const ExperimentStep& step) {
#ifdef M1TMC_HAS_JAVASCRIPT
        nlohmann::json input = nlohmann::json::object();

        if (!trace) {
            trace = std::make_shared<ExperimentTrace>();
        }

        for (const auto& [name, port] : step.javascript->inputs) {
            const auto observe = [&](const string& path, const auto& expression, const auto& value) {
                if (record_values || !value || expression.contains("operation") || expression.contains("collection") || expression.contains("get")) {
                    record_expression("/inputs/" + name + "/value" + path, expression, value);
                }
            };
            auto value = evaluate_input(port.expression, observe);

            if (!value || !experiment_input_matches(*value, port.type)) {
                fail(step, "JavaScript input " + name + ": " + (value ? "expected " + port.type : value.error()));
                return;
            }

            if (!experiment_javascript_safe(*value)) {
                fail(step, "JavaScript input " + name + " exceeds the exact numeric range. Convert the integer to text first.");
                return;
            }

            input[name] = std::move(*value);
        }

        for (const auto& [name, port] : step.javascript->inputs) {
            record_value("javascript_input", input.at(name), port.type, name);
        }

        javascript_used = true;
        pending_javascript = javascript->invoke(step.javascript->function, std::move(input), step.name + ".js");
        status = "waiting for JavaScript at line " + to_string(step.line);
        schedule(JAVASCRIPT_POLL_INTERVAL_MS);
#else
        fail(step, "This build has no JavaScript runtime.");
#endif
    }

    bool retain_matched_input() {
        if (!pending_packet_input) {
            return true;
        }

        pending_packet_input->original.payload = frame.matched_packet->payload;
        if (pending_packet_name) {
            pending_packet_input->original.name = *pending_packet_name;
        }

        auto value = experiment_packet_value(*pending_packet_input);

        if (!value) {
            fail(steps()[frame.next_step - 1], value.error());
            return false;
        }

        const auto retained = retain_input(pending_input_name, std::move(*value));

        if (!retained) {
            fail(steps()[frame.next_step - 1], retained.error());
            return false;
        }

        if (steps()[frame.next_step - 1].scope_end) {
            frame.locals.push_back(frame.next_step - 1);
        }

        pending_packet_input.reset();
        pending_packet_name.reset();

        return true;
    }

#ifdef M1TMC_HAS_JAVASCRIPT
    void resume_javascript() {
        if (pending_javascript.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            schedule(JAVASCRIPT_POLL_INTERVAL_MS);
            return;
        }

        const auto& step = steps()[frame.next_step - 1];

        JavaScriptRuntime::CallResult result;

        try {
            result = pending_javascript.get();
        } catch (const std::exception& error) {
            result = unexpected(error.what());
        }

        if (!result) {
            if (result.error() == JAVASCRIPT_CALL_TIMEOUT) {
                timeout();
            } else {
                fail(step, result.error());
            }

            return;
        }

        const auto& call = *step.javascript;
        const auto mismatch = [&](const string& reason) {
            fail(step, call.legacy_numeric ? "JavaScript must return exactly its declared numeric output." : reason);
        };

        if (!experiment_javascript_safe(*result)) {
            mismatch("JavaScript returned a number outside the exact numeric range.");
            return;
        }

        if (!result->is_object() || result->size() != call.outputs.size()) {
            mismatch("JavaScript must return exactly its named outputs.");
            return;
        }

        for (const auto& [name, type] : call.outputs) {
            if (!result->contains(name) || !experiment_input_matches(result->at(name), type)) {
                mismatch("Invalid JavaScript output " + name + ". Expected " + type + ".");
                return;
            }
        }

        if (const auto valid = validate_experiment_native_value(*result); !valid) {
            fail(step, valid.error());
            return;
        }

        const auto key = "call:" + step.name;

        if (const auto stored = retain_input(key, std::move(*result)); !stored) {
            fail(step, stored.error());
            return;
        }

        cancel_javascript();

        const auto& outputs = frame.inputs.at(key);

        for (const auto& [name, type] : call.outputs) {
            record_value("javascript_output", outputs.at(name), type, name);
        }

        string message = step.name + " completed.";

        if (call.numeric_result()) {
            const auto value = outputs.at(call.outputs.begin()->first).get<double>();
            frame.variables[step.name] = value;
            if (call.legacy_numeric) {
                message = step.name + "=" + format_experiment_value(value);
            }
        }

        status = "running";

        if (emit("Script line " + to_string(step.line) + ": " + message)) {
            schedule(0);
        }
    }
#endif

    void wake_events() {
        if (!events->loss.empty()) {
            ExperimentStep step;
            step.line = handler_line;
            fail(step, events->loss);
        } else if (events->idle && events->pending()) {
            events->idle = false;
            schedule(0);
        }
    }

    void poll_events() {
        if (permission && !permission->load()) {
            stop();
            return;
        }

        if (!current_session()) {
            ExperimentStep step;
            step.line = handler_line;
            fail(step, "The connection, protocol generation or observed target changed.");
            return;
        }

        if (draining) {
            return;
        }

        if (operations && operations->storage) {
            const auto view = operations->storage->status();
            if (!view.failure.empty()) {
                ExperimentStep step;
                step.line = view.line;
                fail(step, view.failure);
                return;
            }
        }

        const auto wake = events->poll(ExperimentEvents::Clock::now());

        wake_events();

        event_timer.expires_at(wake);
        event_timer.async_wait([self = shared_from_this(), generation = generation](const error_code& error) {
            if (!error && self->active() && generation == self->generation) {
                self->dispatch_callback([&] { self->poll_events(); });
            }
        });
    }

    expected<bool, string> matches_target(const ExperimentHandler& handler, const nlohmann::json& reference, ExperimentEventStats& stats) {
        auto target = evaluate_input(*handler.target);

        if (!target) {
            return unexpected(target.error());
        }

        if (target->is_number_integer()) {
            return *target == reference.at("entityId");
        }

        if (experiment_entity_reference(*target)) {
            if (const auto retained = retain_reference(*target); !retained) {
                return unexpected(retained.error());
            }

            if (!current_session()) {
                return unexpected("The selected live entity reference is stale.");
            }

            return *target == reference;
        }

        if (!target->is_object() || (target->value("kind", nlohmann::json{}) != "entity_selector" &&
            target->value("kind", nlohmann::json{}) != "entity_query")) {
            return unexpected("Use an ID, a live reference or an entity selector. A snapshot is not a live target.");
        }

        const auto resolved = resolve_entity(*target);

        if (!resolved) {
            stats.target_issue = resolved.error();
            return false;
        }

        stats.target_issue.clear();
        return *resolved == reference;
    }

    expected<bool, string> bind_event(ExperimentEvents::Pending& item, const ExperimentHandler& handler) {
        auto& event = item.event;
        nlohmann::json value;

        if (item.tick) {
            value = {{"event", "timer"}, {"tick", item.tick}, {"intervalMs", handler.interval_ms}};
        } else {
            if (item.packet_name) {
                event.packet.original.name = *item.packet_name;
            }

            if (!handler.field.empty()) {
                const auto& packet = event.packet.original;
                const auto matches = matches_packet_field_condition({packet.identifier, packet.payload}, packet.context, handler.field);

                if (!matches || !*matches) {
                    return false;
                }
            }

            const auto dropped = event.packet.dropped_events_before;
            if (!script.temporal.empty()) {
                event.packet.dropped_events_before = 0;
            }

            event.state = event_state;
            const bool metadata = operations && !script.sends && handler.field.empty();
            auto prepared = prepare_event_input(handler.region ? &*handler.region : nullptr, *binding, event, {}, metadata);

            if (!prepared) {
                return unexpected(prepared.error());
            }

            value = std::move(*prepared);
            if (dropped) {
                value["droppedEventsBefore"] = to_string(dropped);
            }

            if (handler.snapshot) {
                value["entity"] = item.snapshot;
                for (const auto* key : {"fields", "exactFields", "payload", "unavailableFields"}) {
                    value.erase(key);
                }
            }

            spatial_binding = std::move(event.spatial);
            block_binding = std::move(event.block);
        }

        if (const auto retained = retain_input(handler.name, std::move(value)); !retained) {
            return unexpected(retained.error());
        }

        return true;
    }

    expected<bool, string> event_matches(const ExperimentHandler& handler) {
        frame.evaluation.cursor = 0;

        if (handler.target && !target_checked) {
            const auto& reference = frame.inputs.at(handler.name).at("entity");
            const auto matches = matches_target(handler, reference, events->stats[pending_event->index]);

            if (!matches || !*matches) {
                return matches;
            }

            target_checked = true;
            frame.evaluation = {};
        }

        if (!handler.filter) {
            return true;
        }

        const auto result = evaluate_input(*handler.filter);

        if (!result || !result->is_boolean()) {
            return unexpected(result ? "The event filter must return a boolean." : result.error());
        }

        return result->get<bool>();
    }

    void finish_invocation() {
        if (!event_state->values || events->busy) {
            release_locals();
            auto committed = std::make_shared<const ExperimentInputs>(retained_variables());

            if (permission && !permission->load()) {
                stop();
                return;
            }

            event_state->values = std::move(committed);
            events->busy = false;
        }

        clear_inputs();
        spatial_binding.reset();
        block_binding.reset();
        auto item = events->next();

        if (!item) {
            const auto current = binding ? read_session(session) : std::nullopt;
            const bool transitioned = current && current->state != binding->state;

            if (transitioned || events->finished() || drain_requested) {
                if (drain_outputs()) {
                    return;
                }

                finish_execution(Phase::Completed);
                status = "completed";
                emit(transitioned ? "The observed protocol state ended." : "All event invocation limits reached.");
            } else {
                events->idle = true;
                status = "listening";
            }

            return;
        }

        const auto& handler = script.handlers[item->index];
        current_line = handler_line = handler.line;
        executed_steps = 0;
        work = {};
        source_step = 0;
        step_states.assign(script.steps.size(), ExperimentStepState::Pending);
        step_visits.assign(script.steps.size(), 0);
        frame.inputs = arguments;
        frame.inputs.insert(event_state->values->begin(), event_state->values->end());

        for (const auto& [key, value] : frame.inputs) {
            frame.input_bytes += key.size() + value.dump().size();

            if (experiment_entity_reference(value)) {
                bound_inputs.emplace(key, value);
            }
        }

        const auto bound = bind_event(*item, handler);

        if (!bound) {
            ExperimentStep step;
            step.line = handler.line;
            fail(step, bound.error());
            return;
        }

        if (!*bound) {
            ++events->stats[item->index].filtered;
            schedule(0);
            return;
        }

        pending_event = std::move(item);
        events->busy = true;
        target_checked = false;
        accept_event();
    }

    void accept_event() {
        const auto& handler = script.handlers[pending_event->index];
        const auto accepted = event_matches(handler);

        if (!accepted) {
            ExperimentStep step;
            step.line = handler.line;
            fail(step, accepted.error());
            return;
        }

        frame.evaluation = {};
        frame.call = nullptr;

        if (*accepted) {
            if (operations) {
                operations->event(*pending_event, handler, frame.inputs.at(handler.name));
            }

            events->started(*pending_event);
            frame.next_step = handler.begin;
            invocation_end = handler.end;
            status = "running";
        } else {
            events->busy = false;
            ++events->stats[pending_event->index].filtered;
        }

        pending_event.reset();
        schedule(0);
    }

    ExperimentInputs retained_variables() const {
        ExperimentInputs values;

        if (events) {
            for (size_t i = 0; i < script.handlers.front().begin; ++i) {
                const auto key = "state:" + script.steps[i].name;
                values.emplace(key, frame.inputs.at(key));
            }

            return values;
        }

        for (const auto& [key, value] : frame.inputs) {
            if (key.starts_with("state:")) {
                values.emplace(key, value);
            }
        }

        return values;
    }

    bool drain_outputs() {
        if (!operations) {
            return false;
        }

        operations->stop(false, events.get());

        if (!operations->pending()) {
            if (operations->storage) {
                const auto data = operations->storage->status();
                if (!data.failure.empty()) {
                    ExperimentStep failed;
                    failed.line = data.line;
                    fail(failed, data.failure);
                    return true;
                }
            }

            return false;
        }

        draining = true;
        status = "evaluation complete, waiting for output";
        schedule(2);
        return true;
    }

    void complete_execution() {
        release_locals();
        observe_values();

        if (permission && !permission->load()) {
            stop();
            return;
        }

        if (recorded || event_state || !session) {
            auto retained = retained_variables();

            if (recorded || !session) {
                auto values = retained;

                for (auto& [key, value] : frame.inputs) {
                    if (key.starts_with("call:")) {
                        values.emplace(key, std::move(value));
                    }
                }

                for (const auto& [key, value] : frame.variables) {
                    values.emplace("value:" + key, value);
                }

                result_values = std::make_shared<const ExperimentInputs>(std::move(values));
            }

            if (event_state) {
                auto committed = std::make_shared<const ExperimentInputs>(std::move(retained));
                const std::lock_guard lock(event_state->commit_mutex);

                if (event_state->available()) {
                    event_state->values = std::move(committed);
                }
            }
        }

        if (drain_outputs()) {
            return;
        }

        finish_execution(Phase::Completed);
        status = "completed";

        if (operations) {
            emit("Program evaluation completed. Check storage and HTTP outcomes separately.");
        } else if (recorded) {
            emit("Offline packet calculation completed; no network actions.");
        } else if (!session) {
            emit("Local calculation completed; no network actions.");
        } else {
            emit("Script completed: " + to_string(queued) + " sends queued, " + to_string(replaced) + " forwarding decisions staged. Minecraft acceptance is not confirmed.");
        }
    }

    void configure_network_delay(const ExperimentStep& step) {
        if (!network_delay ||
            !binding ||
            recorded ||
            !binding->ready ||
            !binding->encrypted ||
            binding->state != ProtocolState::Play) {
            fail(step, "Network Delay requires a live compatible encrypted Play session.");
            return;
        }

        std::optional<uint64_t> c2s;
        std::optional<uint64_t> s2c;

        for (const auto& direction : step.argument_order) {
            const auto& expression = step.input->at(direction);
            const auto observe = [&](const string& path, const auto& input, const auto& result) {
                if (input_observer) {
                    input_observer("/" + direction + path, input, result);
                }
            };
            const auto value = evaluate_input(expression, observe);

            if (!value || !value->is_number()) {
                fail(step, value ? "Network Delay input must be numeric." : value.error());
                return;
            }

            const double milliseconds = value->get<double>();

            if (!std::isfinite(milliseconds) ||
                milliseconds < 0 ||
                milliseconds > 10000 ||
                std::floor(milliseconds) != milliseconds) {
                fail(step, "Network Delay requires whole milliseconds in 0..10000.");
                return;
            }

            if (direction == "c2s") {
                c2s = static_cast<uint64_t>(milliseconds);
            } else {
                s2c = static_cast<uint64_t>(milliseconds);
            }
        }

        if (!permission) {
            permission = std::make_shared<std::atomic<bool>>(true);
        }

        const auto result = network_delay(*binding, c2s, s2c, [permission = permission, retained = event_state] {
            return permission->load() && (!retained || retained->available());
        });

        if (!result) {
            fail(step, result.error());
            return;
        }

        emit("Script line " + to_string(step.line) + ": persistent Network Delay configured. Changes release waiting writes FIFO; equal values retain deadlines. Large delays may cause real keep-alive timeouts.");

        schedule(0);
    }

    void dispatch_failed(string_view reason, uint64_t dispatched_generation) {
        if (generation != dispatched_generation) {
            return;
        }

        const bool replacing = phase == Phase::AwaitingReplacement;
        failure_line = current_line;

        ++generation;

        const auto failed_generation = generation;

        try {
            finish_execution(Phase::Failed);
        } catch (...) {
        }

        try {
            if (replacing && cancel) {
                const auto cancel_pending = cancel;
                cancel_pending(session);
            }
        } catch (...) {
        }

        if (generation != failed_generation) {
            return;
        }

        try {
            status = "failed at line " + to_string(current_line) + ": host execution failure: ";
            status += reason;
        } catch (...) {
            status.clear();
            return;
        }

        try {
            emit("Script " + status + ". Previously queued traffic cannot be recalled.");
        } catch (...) {
        }
    }

    template <class Callback> void dispatch_callback(Callback callback) {
        const auto dispatched_generation = generation;

        try {
            callback();
        } catch (const std::exception& error) {
            dispatch_failed(error.what(), dispatched_generation);
        } catch (...) {
            dispatch_failed("Unknown host exception", dispatched_generation);
        }
    }

    boost::asio::steady_timer timer;
    boost::asio::steady_timer event_timer;
    std::unique_ptr<ProgramOperations> operations;
    bool querying = false;
    bool preparing = false;
    bool draining = false;
    bool drain_requested = false;
    std::unique_ptr<ExperimentEvents> events;
    ExperimentInputs arguments;
    size_t invocation_end = 0;
    size_t handler_line = 0;
    size_t confirmed_writes = 0;
    size_t failed_writes = 0;

    Send send;
    std::function<void(string)> output;
    Replace replace;
    CancelReplacement cancel;
    Session read_session;
    Entity read_entity;
    World read_world;
    NetworkDelay network_delay;
    Entities select_entities;
    FunctionFrame frame;
    std::vector<FunctionFrame> callers;
    std::optional<ExperimentEvents::Pending> pending_event;
    bool target_checked = false;
    ExecutionPermission permission;

    std::optional<SessionSnapshot> binding;
    ExperimentScript script;
    ExperimentInputs bound_inputs;
    std::shared_ptr<ExperimentEventState> event_state;
    std::optional<ExperimentSpatialInvocation> spatial_binding;
    std::optional<ExperimentBlockInvocation> block_binding;
    bool recorded = false;
    bool record_values = false;

    std::shared_ptr<ExperimentTrace> trace;
    std::shared_ptr<const ExperimentShownValues> shown_values;
    ExperimentInputObserver input_observer;
    std::shared_ptr<const ExperimentInputs> result_values;

    ExperimentWork work;
    size_t executed_steps = 0;
    size_t failure_line = 0;
    bool waiting_for_delay = false;

    std::optional<PlayPacketEvent> pending_packet_input;
    std::optional<string> pending_packet_name;
    string pending_input_name;

    uint64_t session = 0;
    uint64_t generation = 0;
    uint64_t run_id = 0;

    size_t source_step = 0;
    std::vector<ExperimentStepState> step_states;
    std::vector<size_t> step_visits;
    size_t current_line = 0;

    size_t queued = 0;
    size_t replaced = 0;
    std::map<uint64_t, std::optional<bool>> deliveries;
    string write_error;

    Phase phase = Phase::Idle;
    std::chrono::steady_clock::time_point deadline;
    string status = "idle";
#ifdef M1TMC_HAS_JAVASCRIPT
    std::unique_ptr<JavaScriptRuntime> javascript;
    std::future<JavaScriptRuntime::CallResult> pending_javascript;
    bool javascript_used = false;
#endif
};

expected<nlohmann::json, string> ExperimentRunner::State::prepare_event_input(const ExperimentRegion* region_definition, const SessionSnapshot& binding, const ExperimentEventInvocation& event, string_view source, bool metadata) const {
    const auto session = binding.number;
    const auto protocol_version = *binding.protocol;
    nlohmann::json packet;

    if (!event.state ||
        !event.state->available() ||
        !binding.inspecting ||
        binding.identity.empty()) {
        return unexpected("Event input is unavailable or its lifetime was cancelled.");
    }

    if (event.block) {
        const auto& observed = event.block->observation;
        const auto& change = event.block->change;
        const auto world = read_world ? read_world(session) : nullptr;
        const auto& region = *region_definition;
        const auto& position = observed.action ? observed.action->position : change.position;
        const bool kind_matches = region.block_changes ? !observed.action : observed.action && observed.action->kind == region.block_action;

        if (!kind_matches ||
            !world ||
            !current_world_block_observation(*world, observed, change) ||
            observed.session != binding.identity ||
            observed.protocol_generation != binding.protocol_generation ||
            observed.protocol != protocol_version ||
            observed.dimension != region.dimension ||
            !region.contains({static_cast<double>(position[0]), static_cast<double>(position[1]), static_cast<double>(position[2])})) {
            event.state->invalidate();
            return unexpected("Block event is stale or does not match the observed target and event type.");
        }

        packet = {
            {"position", position},
            {"dimension", observed.dimension},
            {"region", experiment_region_value(region)},
            {"sequence", to_string(observed.sequence)},
            {"elapsedUs", to_string(observed.elapsed_us)},
            {"timestampUnixUs", to_string(observed.timestamp_unix_us)},
            {"session", observed.session},
            {"protocolVersion", observed.protocol},
            {"protocolGeneration", to_string(observed.protocol_generation)},
            {"world", to_string(observed.world)},
            {"observation", {{"packetId", observed.packet_id}, {"packet", observed.packet_name}, {"state", "play"}}}
        };

        if (observed.action) {
            const auto& action = *observed.action;
            packet["event"] = "block_" + action.kind;
            packet["action"] = action.kind;

            if (!action.phase.empty()) {
                packet["phase"] = action.phase;
            }

            packet["details"] = action.details;
            packet["origin"] = "observed_client";
            packet["outcome"] = "unconfirmed client attempt";
            packet["observation"]["direction"] = "c2s";
            packet["source"] = "observed client block action";
        } else {
            const auto& mapping = observed.mapping;
            const auto state_value = [&](std::uint16_t id) {
                nlohmann::json value = {{"id", id}};

                if (const auto* identity = mapping ? mapping->find(observed.protocol, id, observed.release) : nullptr) {
                    value["name"] = identity->name;
                    value["properties"] = identity->properties;
                }

                return value;
            };

            packet["event"] = "block_change";
            packet["previousState"] = state_value(change.previous);
            packet["newState"] = state_value(change.current);
            packet["chunkLifetime"] = to_string(change.loaded_sequence);
            packet["observation"]["direction"] = "s2c";
            packet["source"] = "observed block state transition";
        }
    } else if (event.spatial) {
        const auto& observed = *event.spatial;

        const auto entity = read_entity ? read_entity(session, observed.entity.id) : std::nullopt;

        if ((region_definition && observed.region != *region_definition) ||
            observed.session_identity != binding.identity ||
            observed.protocol_generation != binding.protocol_generation ||
            !observed.sequence ||
            !observed.entity.position ||
            !entity ||
            entity->world != observed.world ||
            entity->generation != observed.entity.lifetime ||
            entity->protocol != protocol_version ||
            entity->local_player != observed.entity.local_player ||
            (entity->state != EntityState::Spawned && entity->state != EntityState::ReferenceOnly) ||
            !entity->position_issue.empty() ||
            (observed.region.local_player && !entity->local_player) ||
            std::any_of(observed.previous.begin(), observed.previous.end(), [](double coordinate) { return !std::isfinite(coordinate); }) ||
            observed.entity.position->sequence != observed.sequence ||
            (region_definition && (observed.region.contains(observed.previous) == observed.region.entering ||
                observed.region.contains({observed.entity.position->x, observed.entity.position->y, observed.entity.position->z}) != observed.region.entering))) {
            event.state->invalidate();
            return unexpected("Region event is stale or lacks a confirmed observed transition.");
        }

        const auto& position = *observed.entity.position;

        packet = {
            {"event", observed.region.entering ? "enter" : "leave"},
            {"region", experiment_region_value(observed.region)},
            {"position", {position.x, position.y, position.z}},
            {"previousPosition", observed.previous},
            {"entity", {
                {"kind", "entity_reference"},
                {"entityId", entity->id},
                {"localPlayer", entity->local_player},
                {"session", observed.session_identity},
                {"protocolGeneration", to_string(observed.protocol_generation)},
                {"world", to_string(observed.world)},
                {"lifetime", to_string(observed.entity.lifetime)}
            }},
            {"sequence", to_string(observed.sequence)},
            {"elapsedUs", to_string(observed.elapsed_us)},
            {"timestampUnixUs", to_string(observed.timestamp_unix_us)},
            {"observation", {
                {"packet", position.packet_name},
                {"direction", position.direction == PacketDirection::ClientToServer ? "c2s" : "s2c"},
                {"anchorSequence", to_string(position.anchor_sequence)},
                {"accumulated", position.relative}
            }},
            {"session", observed.session_identity},
            {"protocolVersion", protocol_version},
            {"world", to_string(observed.world)},
            {"source", "observed entity position transition"}
        };

        if (!region_definition) {
            packet["event"] = "position";
            packet.erase("region");
            packet.erase("previousPosition");
            packet["source"] = "observed entity position";
        }
    } else {
        const auto& observed = event.packet;

        if (observed.dropped_events_before) {
            event.state->invalidate();
            return unexpected("Packet event loss invalidated the retained session state.");
        }

        if (!event.state->available() ||
            observed.origin != PlayPacketOrigin::Received ||
            observed.injected ||
            observed.delivery ||
            observed.interception ||
            observed.decode_error ||
            observed.replay_of ||
            observed.draft_id ||
            !observed.sequence ||
            observed.original.context.protocol_version != protocol_version ||
            (observed.original.context.direction != PacketDirection::ClientToServer &&
                observed.original.context.direction != PacketDirection::ServerToClient)) {
            return unexpected("Packet event input is stale, incomplete or not an eligible original observation.");
        }
    }

    auto& retained = *event.state;

    if (!retained.recorded_binding.is_null()) {
        return unexpected("Offline state cannot be used for live execution.");
    }

    if (event.spatial || event.block) {
        const auto world = event.spatial ? event.spatial->world : event.block->observation.world;

        if (retained.spatial_world && retained.spatial_world != world) {
            retained.invalidate();
            return unexpected("Region event state belongs to another observed world lifetime.");
        }

        retained.spatial_world = world;
    }

    if (retained.binding &&
        (retained.binding->identity != binding.identity || retained.binding->number != session ||
            retained.binding->protocol_generation != binding.protocol_generation || retained.binding->state != binding.state ||
            retained.binding->protocol != protocol_version || retained.source != source)) {
        retained.invalidate();
        return unexpected("Packet event state belongs to another session, generation or reviewed source.");
    }

    if (!event.spatial && !event.block) {
        auto value = experiment_packet_value(event.packet);

        if (!value) {
            retained.invalidate();
            return unexpected(value.error());
        }

        if (!metadata && value->at("decodeStatus") == "malformed") {
            retained.invalidate();
            return unexpected("Triggering packet failed structured validation.");
        }

        packet = std::move(*value);
    }

    size_t bytes = packet.dump().size();

    if (retained.values) {
        for (const auto& [key, value] : *retained.values) {
            bytes += value.dump().size();
        }
    }

    if (bytes > MAXIMUM_SCRIPT_INPUT_BYTES) {
        retained.invalidate();
        return unexpected("Event input and retained state exceed the shared 1 MiB input budget.");
    }

    retained.binding = binding;

    return packet;
}

ExperimentRunner::ExperimentRunner(io_context& context, Send send, std::function<void(string)> output, Replace replace, CancelReplacement cancel, Session session, Entity entity, World world, NetworkDelay network_delay, Entities entities)
    : state(std::make_shared<State>(context, std::move(send), std::move(output), std::move(replace), std::move(cancel), std::move(session), std::move(entity), std::move(world), std::move(network_delay), std::move(entities))) {
}

ExperimentRunner::~ExperimentRunner() {
    state->stop();
    state->send = {};
    state->output = {};
    state->replace = {};
    state->cancel = {};
    state->read_session = {};
    state->read_entity = {};
    state->read_world = {};
    state->network_delay = {};
}

string ExperimentRunner::run(uint64_t session, std::int32_t protocol_version, string_view source, const ExperimentEventInvocation* event, ExecutionPermission permission, const ExperimentInputs& bound_inputs, const ProgramAccess& access, ExperimentStart start) {
    if (permission && !permission->load()) {
        return "Execution was cancelled before acceptance.";
    }

    if (state->active()) {
        return "A script is already running. Stop it before starting another.";
    }

    if (state->operations && state->operations->pending()) {
        return "Wait for storage and delivery to finish before starting another program.";
    }

    if (!is_supported_interception_protocol(protocol_version)) {
        return "The selected session has no supported protocol.";
    }

    const ExperimentScript* script;
    std::optional<ExperimentScript> parsed;

    if (event &&
        event->state &&
        event->state->source == source &&
        event->state->program) {
        script = &*event->state->program;
    } else {
        auto checked = parse_experiment_script(source);
        if (!checked) {
            return checked.error();
        }
        parsed = std::move(*checked);
        script = &*parsed;
    }

    if (script->protocol_version != protocol_version) {
        return "Script protocol " + to_string(script->protocol_version) + " does not match session protocol " + to_string(protocol_version) + ".";
    }

    if (!session && experiment_requires_session(*script)) {
        return "This workflow reads live state or uses packet operations. Choose a compatible Minecraft connection.";
    }

    const auto checked_inputs = validate_experiment_inputs(*script, bound_inputs);

    if (!checked_inputs) {
        return checked_inputs.error();
    }

    if (!session && experiment_inputs_require_session(bound_inputs)) {
        return "Live target inputs require their original Minecraft connection.";
    }

    if (event &&
        (script->region.has_value() != (event->spatial.has_value() || event->block.has_value()) || (event->spatial && event->block) ||
            (script->region && script->region->block_event() != event->block.has_value()))) {
        return "The event input does not match this workflow trigger.";
    }

    if (event && !script->handlers.empty() && (script->handlers.size() != 1 || script->handlers.front().kind == ExperimentEventKind::Timer ||
            script->handlers.front().kind == ExperimentEventKind::Entity || script->sends)) {
        return "Enable the complete event program instead of supplying one observation.";
    }

    if (script->handlers.empty() && (!script->event_input.empty()) != (event != nullptr)) {
        return "Event handlers require their observed input and an explicit event-state lifetime.";
    }

    const bool uses_javascript = std::any_of(script->steps.begin(), script->steps.end(), [](const ExperimentStep& step) {
        return step.action == ExperimentAction::JavaScript;
    });

    std::optional<SessionSnapshot> binding;

    const bool requires_binding = !script->handlers.empty() || state->read_session || event || uses_javascript ||
        !bound_inputs.empty() || !script->observations.empty() || (!script->functions.empty() && experiment_requires_session(*script)) ||
        find_experiment_step(*script, [](const ExperimentStep& step) {
            const bool legacy_numeric = step.action == ExperimentAction::Let || step.action == ExperimentAction::If ||
                step.action == ExperimentAction::SetValue || step.action == ExperimentAction::Return;

            return experiment_step_reads_live_state(step) || (step.input && !legacy_numeric) ||
                (step.action == ExperimentAction::Await && !step.name.empty());
        });

    if (session && requires_binding) {
        binding = state->read_session ? state->read_session(session) : std::nullopt;

        if (!binding ||
            binding->number != session ||
            binding->protocol != protocol_version ||
            (event ? !event->eligible_session(*binding) :
                !script->handlers.empty() ? binding->state != script->handlers.front().state ||
                    (!binding->can_run_packet_handler() && !(binding->can_observe_entities() && experiment_accepts_observation_session(*script))) :
                !binding->ready || !binding->encrypted || binding->state != ProtocolState::Play)) {
            if (event && event->state) {
                event->state->invalidate();
            }

            return "Execution requires a current eligible session reader; non-Play execution is observation-only.";
        }

        if (event &&
            !event->spatial &&
            !event->block) {
            binding->state = event->packet.original.context.state;
            binding->protocol_generation = *event->packet.protocol_generation;
        }
    }

    nlohmann::json event_input;

    if (event) {
        auto prepared = state->prepare_event_input(script->region ? &*script->region : nullptr, *binding, *event, source);

        if (!prepared) {
            return prepared.error();
        }

        event_input = std::move(*prepared);

        if (parsed) {
            auto& retained = *event->state;
            retained.source = source;
            retained.program = std::move(*parsed);
            script = &*retained.program;
        }
    }

    if (uses_javascript) {
#ifdef M1TMC_HAS_JAVASCRIPT
        const auto started = state->prepare_javascript();

        if (!started) {
            return "JavaScript startup failed: " + started.error();
        }
#else
        return "This build has no JavaScript runtime; nothing executed.";
#endif
    }

    std::unique_ptr<ProgramOperations> operations;

    if (!script->datasets.empty() || !script->webhooks.empty() || !script->temporal.empty()) {
        if (event) {
            return "Enable the complete program for dataset, temporal or integration operations.";
        }

        operations = std::make_unique<ProgramOperations>();
        if (auto result = operations->start(*script, source, access, session); !result) {
            return result.error();
        }
    }

    state->operations = std::move(operations);

    if (state->session != session && state->permission) {
        state->permission->store(false);
    }

    state->permission = std::move(permission);
    state->binding = std::move(binding);
    state->spatial_binding = event ? event->spatial : std::nullopt;
    state->block_binding = event ? event->block : std::nullopt;
    state->recorded = false;
    state->record_values = access.observe_expressions;

    state->start_run(session, event ? *script : std::move(*parsed), event ? event->state : nullptr, std::move(event_input), bound_inputs, start);

    if (state->preparing) {
        return "Preparing program resources. No steps have run.";
    }

    return session ? "Script started for session " + to_string(session) + ". Stop cancels future steps."
                   : "Script started locally. No Minecraft connection is used.";
}

expected<void, string> ExperimentRunner::validate_recorded(const ExperimentScript& script) {
    if (!script.datasets.empty() || !script.webhooks.empty() || !script.temporal.empty()) {
        return unexpected("Offline replay cannot access datasets, temporal history or webhooks.");
    }

    if (script.event_input.empty() || script.region || (!script.handlers.empty() && (script.handlers.size() != 1 || script.handlers.front().kind != ExperimentEventKind::Packet))) {
        return unexpected("Offline testing requires a Packet event workflow; live world transitions are not reconstructed by replay.");
    }

    for (const auto& [line, observation] : script.observations) {
        if (experiment_input_requires_live_state(observation.second)) {
            return unexpected("Live entity state cannot be read during offline replay. Use a recorded snapshot instead.");
        }
    }

    if ((!script.handlers.empty() && script.handlers.front().filter && experiment_input_requires_live_state(*script.handlers.front().filter)) ||
        find_experiment_step(script, experiment_step_reads_live_state)) {
        return unexpected("Live entity state cannot be read during offline replay. Use a recorded snapshot instead.");
    }

    const auto* unsupported = find_experiment_step(script, [](const ExperimentStep& step) {
        return step.action != ExperimentAction::Show && !experiment_calculation(step.action);
    });

    if (unsupported) {
        return unexpected("Offline replay supports native values, state, conditions and loops only; unsupported action at line " + to_string(unsupported->line) + ". Nothing executed.");
    }

    return {};
}

expected<void, string> ExperimentRunner::run_recorded(string_view source, const CaptureRecord& record, std::shared_ptr<ExperimentEventState> retained, bool record_values) {
    if (state->active() || (state->operations && state->operations->pending())) {
        return unexpected("A calculation is already running.");
    }

    if (!retained ||
        !retained->available() ||
        retained->binding) {
        return unexpected("Offline replay requires its own valid retained-state lifetime.");
    }

    const ExperimentScript* script = nullptr;
    std::optional<ExperimentScript> parsed;
    if (retained->program && retained->source == source) {
        script = &*retained->program;
    } else {
        auto checked = parse_experiment_script(source);
        if (!checked) {
            return unexpected(checked.error());
        }
        parsed = std::move(*checked);
        script = &*parsed;
    }

    if (script->event_input.empty() || script->protocol_version != record.context.protocol_version) {
        return unexpected("Offline replay requires a Packet event workflow with the recorded protocol version.");
    }

    if (const auto supported = validate_recorded(*script); !supported) {
        return supported;
    }

    auto packet = experiment_packet_value(record);

    if (!packet) {
        retained->invalidate();
        return unexpected(packet.error());
    }

    if (packet->at("decodeStatus") == "malformed") {
        retained->invalidate();
        return unexpected("Recorded payload is malformed; calculation rejected.");
    }

    if (packet->contains("droppedEventsBefore") && packet->at("droppedEventsBefore") != "0") {
        retained->invalidate();
        return unexpected("Recorded event loss prevents reliable retained-state calculations.");
    }

    nlohmann::json binding{{"session", record.session}, {"protocol", record.context.protocol_version}};

    if (packet->contains("protocolGeneration")) {
        binding["generation"] = packet->at("protocolGeneration");
    }

    if ((!retained->recorded_binding.is_null() && retained->recorded_binding != binding) || (!retained->source.empty() && retained->source != source)) {
        retained->invalidate();
        return unexpected("Offline state belongs to another recorded session, generation, protocol or source.");
    }

    if (record.sequence <= retained->recorded_sequence) {
        retained->invalidate();
        return unexpected("Offline observations must retain increasing recorded sequence order within each session.");
    }

    size_t bytes = packet->dump().size();

    if (retained->values) {
        for (const auto& [key, value] : *retained->values) {
            bytes += value.dump().size();
        }
    }

    if (bytes > MAXIMUM_SCRIPT_INPUT_BYTES) {
        retained->invalidate();
        return unexpected("Offline packet and retained values exceed the shared 1 MiB input budget.");
    }

    retained->recorded_binding = std::move(binding);
    retained->recorded_sequence = record.sequence;
    retained->source = source;

    if (parsed) {
        retained->program = std::move(*parsed);
        script = &*retained->program;
    }

    state->binding.reset();
    state->permission.reset();
    state->spatial_binding.reset();
    state->block_binding.reset();

    state->operations.reset();
    state->recorded = true;
    state->record_values = record_values;

    state->start_run(0, *script, std::move(retained), std::move(*packet));

    return {};
}

std::expected<bool, string> ExperimentRunner::activate() {
    if (!state->preparing || !state->active()) {
        return unexpected("There is no prepared program to activate.");
    }

    if ((state->permission && !state->permission->load()) || !state->current_session()) {
        return unexpected("Permission, connection or entity lifetime changed before activation.");
    }

    if (state->operations) {
        if (!state->operations->authorized()) {
            return unexpected("Destination authorization changed before activation.");
        }

        if (state->operations->storage) {
            const auto storage = state->operations->storage->status();

            if (!storage.failure.empty()) {
                return unexpected(storage.failure);
            }

            if (!storage.ready) {
                return false;
            }
        }
    }

    if (state->events) {
        state->events->start_timers();
    }

    state->activate();
    return true;
}

string ExperimentRunner::stop() {
    if (!state->active()) {
        if (state->event_state) {
            state->event_state->invalidate();
        }
        return "No script is running.";
    }

    state->stop();

    if (state->operations) {
        return "Program stopped. Previously committed rows and external deliveries cannot be undone.";
    }

    return state->session ? "Script stopped. Previously queued sends and staged replacements are not undone." : "Local calculation stopped.";
}

void ExperimentRunner::wait_for_outputs() {
    if (!state->active() && state->operations) {
        state->operations->wait_for_outputs();
    }
}

void ExperimentRunner::drain() {
    if (state->events && state->active() && !state->preparing && !state->draining) {
        state->drain_requested = true;

        if (state->events->idle) {
            state->events->idle = false;
            state->schedule(0);
        }
    }
}

string ExperimentRunner::status() const {
    string operations;

    if (state->operations) {
        const auto view = snapshot();
        const auto& data = view.datasets;
        const auto& delivery = view.deliveries;
        operations = " | rows accepted=" + to_string(data.accepted) + " committed=" + to_string(data.committed) +
            " pending=" + to_string(data.pending()) + " failed=" + to_string(data.failed) + " cancelled=" + to_string(data.cancelled) +
            " rejected=" + to_string(data.rejected) + " overflow=" + to_string(data.overflow) + " | HTTP accepted=" + to_string(delivery.accepted) +
            " pending=" + to_string(delivery.pending()) + " acknowledged=" + to_string(delivery.succeeded) + " failed=" + to_string(delivery.failed) +
            " uncertain=" + to_string(delivery.uncertain) + " throttled=" + to_string(delivery.throttled) +
            " cancelled=" + to_string(delivery.cancelled) + " expired=" + to_string(delivery.expired) +
            " rate_limited=" + to_string(delivery.rate_limited) + " overflow=" + to_string(delivery.overflow);
    }

    if (state->events) {
        ExperimentEventStats total;

        for (const auto& count : state->events->stats) {
            total.invoked += count.invoked;
            total.pending += count.pending;
            total.skipped += count.skipped;
            total.cooldown += count.cooldown;
            total.filtered += count.filtered;
            total.dropped += count.dropped;

            if (!count.target_issue.empty()) {
                total.target_issue = " " + count.target_issue;
            }
        }

        return state->status + " | invoked=" + to_string(total.invoked) + " pending=" + to_string(total.pending) +
            " skipped=" + to_string(total.skipped) + " cooldown=" + to_string(total.cooldown) +
            " filtered=" + to_string(total.filtered) + " dropped=" + to_string(total.dropped) + total.target_issue + operations;
    }

    return "Script " + state->status + (state->session ? " | session=" + to_string(state->session) : string(" | local")) +
        " | steps=" + to_string(state->root_step()) + "/" + to_string(state->script.steps.size()) + " | queued=" + to_string(state->queued) +
        " | replaced=" + to_string(state->replaced) + operations;
}

ExperimentPhase ExperimentRunner::phase() const {
    return state->phase;
}

ExperimentSnapshot ExperimentRunner::snapshot() const {
    ExperimentSnapshot result;
    result.run_id = state->run_id;
    result.session = state->session;
    result.protocol = state->script.protocol_version;
    result.phase = state->phase;
    result.step = state->root_step();
    result.source_step = state->source_step;
    result.step_states = state->step_states;
    result.step_visits = state->step_visits;
    result.total_steps = state->script.steps.size();
    result.source_line = state->current_line;
    result.queued = state->queued;
    result.replaced = state->replaced;
    result.result_values = state->result_values;
    result.trace = state->trace;
    result.shown_values = state->shown_values;
    result.message = state->status;
    result.preparing = state->preparing;
    result.listening = state->events && state->active() && state->events->idle && !state->events->pending();

    bool pending_operation = state->phase == ExperimentPhase::AwaitingPacket ||
        state->phase == ExperimentPhase::AwaitingReplacement ||
        state->waiting_for_delay || state->querying;
#ifdef M1TMC_HAS_JAVASCRIPT
    pending_operation = pending_operation || state->pending_javascript.valid();
#endif

    if (state->active() &&
        pending_operation &&
        (!state->event_state || state->event_state->available()) &&
        state->current_session()) {
        result.active_source_line = state->current_line;
    }

    if (state->phase == ExperimentPhase::Failed || state->phase == ExperimentPhase::TimedOut) {
        result.failure_source_line = state->failure_line;
    }

    if (state->event_state) {
        result.session_values = state->event_state->values;
    }

    if (state->operations) {
        state->operations->snapshot(result);

        if (state->events) {
            result.temporal.ordering += state->events->ordering;
            result.datasets.rejected += state->events->malformed;
        }
    }

    result.write_error = state->write_error;
    result.written = state->confirmed_writes;
    result.write_failed = state->failed_writes;

    if (state->events) {
        result.handlers = state->events->stats;
        result.handler_line = state->handler_line;
    }

    for (const auto& [sequence, written] : state->deliveries) {
        if (!written.has_value()) {
            ++result.unconfirmed;
        } else if (*written) {
            ++result.written;
        } else {
            ++result.write_failed;
        }
    }

    return result;
}

std::function<void(uint64_t, const PlayPacketEvent&)> ExperimentRunner::observer() {
    return [weak = std::weak_ptr<State>(state)](uint64_t session, const PlayPacketEvent& event) {
        if (const auto locked = weak.lock()) {
            locked->dispatch_callback([&] { locked->observe(session, event); });
        }
    };
}

void ExperimentRunner::observe_blocks(uint64_t session, const WorldBlockObservation& event) {
    if (state->events && state->active() && !state->preparing && state->binding && state->session == session &&
        event.session == state->binding->identity && event.protocol_generation == state->binding->protocol_generation &&
        event.protocol == state->binding->protocol) {
        state->dispatch_callback([&] {
            state->events->observe(event);
            state->wake_events();
        });
    }
}

std::function<void(uint64_t)> ExperimentRunner::closed_observer() {
    return [weak = std::weak_ptr<State>(state)](uint64_t session) {
        if (const auto locked = weak.lock()) {
            locked->dispatch_callback([&] { locked->session_closed(session); });
        }
    };
}

}
