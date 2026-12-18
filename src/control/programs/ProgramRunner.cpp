// SPDX-License-Identifier: MPL-2.0

#include "control/ProgramRunner.hpp"

#include "control/EntityAliases.hpp"
#include "control/ProgramEvents.hpp"
#include "control/NativeLibrary.hpp"
#include "control/ProgramOperations.hpp"

#include "capture/CaptureReader.hpp"
#include "control/ProgramFlow.hpp"
#include "control/ProgramValue.hpp"
#include "protocol/PacketFieldEditor.hpp"
#include "protocol/PacketValidation.hpp"
#include "protocol/ProtocolVersion.hpp"

#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <set>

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

bool ProgramEventInvocation::eligible_session(const SessionSnapshot& session) const {
    if (block) {
        return session.can_process_spatial_event(block->observation.protocol_generation) && session.identity == block->observation.session;
    }

    if (spatial) {
        return session.can_process_spatial_event(spatial->protocol_generation) && session.identity == spatial->session_identity;
    }

    return packet.protocol_generation && session.can_process_packet_handler(packet.original.context.state, *packet.protocol_generation) &&
        session.identity == packet.session_id;
}

static uint64_t event_sequence(const ProgramEventInvocation& event) {
    if (event.block) {
        return event.block->observation.sequence;
    }
    return event.spatial ? event.spatial->sequence : event.packet.sequence;
}

static bool supplied_packet_matches(const ProgramHandler& handler, const PacketContext& context, std::int32_t identifier, const std::vector<std::byte>& payload) {
    if (!program_packet_matches(handler, context, identifier)) {
        return false;
    }

    return handler.field.empty() || matches_packet_field_condition({identifier, payload}, context, handler.field).value_or(false);
}

static size_t input_bytes(const ProgramInputs& inputs) {
    size_t bytes = 0;

    for (const auto& [key, value] : inputs) {
        bytes += key.size() + value.dump().size();
    }

    return bytes;
}

struct ProgramRunner::State : std::enable_shared_from_this<State> {
    using Phase = ProgramPhase;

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
        const ProgramFunction* function = nullptr;
        size_t next_step = 0;
        size_t input_bytes = 0;
        ProgramInputs inputs;
        std::vector<Loop> loops;
        std::vector<size_t> locals;
        std::map<string, PacketTemplate> templates;
        std::optional<MinecraftPacket> matched_packet;
        PacketContext matched_context{};
        uint64_t matched_sequence = 0;
        ProgramEvaluation evaluation;
        const nlohmann::json* call = nullptr;
        size_t line = 0;
        size_t trace_step = 0;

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

    State(io_context& context, Send send, std::function<void(string)> output, Replace replace, CancelReplacement cancel, Session session, Entity entity, World world, NetworkDelay network_delay, Entities entities, Interface minecraft)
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
          select_entities(std::move(entities)),
          minecraft(std::move(minecraft)) {}

    bool active() const {
        return phase == Phase::Running || phase == Phase::AwaitingPacket || phase == Phase::AwaitingReplacement;
    }

    static expected<void, string> check_event_budget(const ProgramHandler& handler, const nlohmann::json& packet, ProgramEventState& retained, const ProgramInputs& inputs = {}) {
        const auto state_bytes = retained.values ? input_bytes(*retained.values) : 0;
        const auto bytes = handler.name.size() + packet.dump().size() + state_bytes + input_bytes(inputs);

        if (bytes > MAXIMUM_SCRIPT_INPUT_BYTES) {
            retained.invalidate();
            return unexpected("Event input and retained state exceed the shared 1 MiB input budget.");
        }

        return {};
    }

    expected<nlohmann::json, string> prepare_event_input(const ProgramRegion* region_definition, const SessionSnapshot& binding, const ProgramEventInvocation& event, string_view source, bool metadata = false) const;

    void start_run(uint64_t number, Program parsed, std::shared_ptr<ProgramEventState> retained, nlohmann::json event_input, const ProgramInputs& supplied = {}, ProgramStart start = ProgramStart::Immediate, bool selected = true) {
        querying = false;
        draining = false;
        drain_requested = false;
        events.reset();
        supplied_event.reset();
        target_checked = false;
        handler_line = 0;
        arguments.clear();
        confirmed_writes = 0;
        failed_writes = 0;
        result_values.reset();
        shown_values.reset();
        output_history.reset();
        trace = record_values ? std::make_shared<ProgramTrace>() : nullptr;
        previous_traces.clear();
        before_filter.reset();
        if (trace && !recorded) {
            trace_start = std::chrono::steady_clock::now();
            trace->invocation = 1;
        }
        input_observer = trace
            ? ProgramInputObserver([this](const auto& path, const auto& expression, const auto& value) { record_expression(path, expression, value); })
            : ProgramInputObserver{};

        clear_inputs();

        for (const auto& [name, value] : supplied) {
            if (program_entity_reference(value)) {
                bound_inputs.emplace(name, value);
            }
        }

        frame.inputs = supplied;

        event_state = std::move(retained);

        if (event_state) {
            if (event_state->values) {
                frame.inputs.insert(event_state->values->begin(), event_state->values->end());
            }

            frame.inputs.emplace(parsed.handlers.front().name, std::move(event_input));
        }

        frame.input_bytes = input_bytes(frame.inputs);
        script = std::move(parsed);
        invocation_end = script.steps.size();

        if (event_state) {
            supplied_event.emplace();
            supplied_event->filtered = !selected;
        } else if (!script.handlers.empty()) {
            events = std::make_unique<ProgramEvents>(script);
            event_state = std::make_shared<ProgramEventState>();
            invocation_end = script.handlers.front().begin;
            arguments = supplied;
        }

        session = number;
        lost_observations = 0;
        last_received_sequence = 0;

        frame.next_step = supplied_event && event_state->values ? script.handlers.front().begin : 0;
        executed_steps = 0;
        invocation_packets = 0;
        work = {};
        failure_line = 0;
        source_step = 0;
        step_states.assign(script.steps.size(), ProgramStepState::Pending);
        step_visits.assign(script.steps.size(), 0);
        current_line = 0;

        if (trace && supplied_event && event_state->values) {
            for (size_t i = 0; i < frame.next_step; ++i) {
                const auto& declaration = script.steps[i];
                const auto& value = event_state->values->at("state:" + declaration.name);
                auto entry = preview_value("kept variable " + declaration.name, value.at("value"), declaration.field);
                entry.line = declaration.line;
                append_trace(std::move(entry));
            }
        }

        queued = 0;
        replaced = 0;

        deliveries.clear();
        write_error.clear();
        ++run_id;
        interface_notices.clear();

        phase = Phase::Running;
        ++generation;
        preparing = start == ProgramStart::Prepare;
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
        timer_menu.reset();
        bound_inputs.clear();
    }

    void finish_execution(Phase terminal, const string* failure = nullptr) {
        if (operations) {
            operations->stop(terminal != Phase::Completed, events.get());
        }

        preparing = false;
        phase = terminal;
        if (interface_owner) {
            const auto owner = std::exchange(interface_owner, 0);
            InterfaceRequest release{owner, {}, {}, {}};
            release.let_messages_expire = terminal == Phase::Completed;
            const auto result = minecraft(*binding, release);
            if (result) {
                track_interface(*result);
            } else {
                write_error = result.error();
            }
        }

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

        if (failure && trace && !trace->finished) {
            record_value("failure", {}, {}, {}, *failure);
        }
        if (trace && trace->invocation && !trace->finished) {
            keep_candidate();
            auto& current = writable_trace();
            if (auto* visit = open_visit()) {
                if (terminal == Phase::Completed) {
                    visit->outcome = ProgramVisit::Outcome::Completed;
                } else if (terminal == Phase::TimedOut) {
                    visit->outcome = ProgramVisit::Outcome::TimedOut;
                } else if (terminal == Phase::Failed && failure_line && visit->line == failure_line) {
                    visit->outcome = ProgramVisit::Outcome::Failed;
                } else {
                    visit->outcome = ProgramVisit::Outcome::Stopped;
                }
            }
            current.finished = true;
        }

        waiting_for_delay = false;
        clear_inputs();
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

    const std::vector<ProgramStep>& steps() const {
        return frame.function ? frame.function->steps : script.steps;
    }

    void enter_function(ProgramEvaluation::Call call) {
        const auto& name = call.expression->at("invoke").get_ref<const string&>();
        const auto& function = script.functions.at(name);
        ProgramStep site;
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

            if (!program_input_matches(argument, type)) {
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
        if (auto* visit = open_visit()) {
            visit->outcome = ProgramVisit::Outcome::Suspended;
        }
        callers.push_back(std::move(frame));
        frame = std::move(callee);
        schedule(0);
    }

    void resume_caller(const ProgramStep& step, std::optional<nlohmann::json> result = {}) {
        frame = std::move(callers.back());
        callers.pop_back();

        if (result) {
            frame.evaluation.completed.push_back({frame.call, std::move(*result), true});
        } else {
            frame.call = nullptr;
            frame.evaluation = {};
        }

        if (frame.retained_bytes() > MAXIMUM_SCRIPT_INPUT_BYTES) {
            fail(step, "Function result exceeds the shared 1 MiB value budget.");
            return;
        }

        current_line = frame.line;
        begin_visit(true);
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

            const auto key = step.action == ProgramAction::Await ? step.name : "state:" + step.name;
            frame.input_bytes -= frame.inputs.at(key).dump().size();
            frame.inputs.erase(key);
            frame.locals.pop_back();
        }
    }

    ProgramTraceEntry observe_value(const nlohmann::json& expression, const string& declared) {
        const auto value = evaluate_input(expression);
        const auto type = declared == "auto" && value ? program_input_type(*value) : declared;

        if (!value) {
            return preview_value("show_any", {}, type, {}, value.error());
        }

        if (!program_input_matches(*value, type)) {
            return preview_value("show_any", {}, type, {}, "Connected value has an incompatible type.");
        }

        return preview_value("show_any", *value, type);
    }

    void show(const ProgramStep& step) {
        auto entry = observe_value(*step.input, step.field);

        auto values = shown_values ? std::make_shared<ProgramShownValues>(*shown_values) : std::make_shared<ProgramShownValues>();
        constexpr size_t maximum_outputs = 64;
        if (!output_history) {
            output_history = std::make_shared<ProgramOutput>();
        } else if (output_history.use_count() > 1) {
            output_history = std::make_shared<ProgramOutput>(*output_history);
        }
        if (output_history->entries.size() == maximum_outputs) {
            output_history->entries.erase(output_history->entries.begin());
            ++output_history->omitted;
        }

        output_history->entries.push_back(std::make_shared<const ProgramTraceEntry>(entry));
        (*values)[step.line] = output_history->entries.back();
        shown_values = std::move(values);

        if (trace) {
            append_trace(entry);
        }

        if (!entry.error.empty()) {
            fail(step, entry.error);
            return;
        }

        if (emit("Script line " + to_string(step.line) + ": " + entry.display())) {
            schedule(0);
        }
    }

    void execute_next_step() {
        if (!frame.call) {
            release_locals();

            if (!frame.function) {
                source_step = frame.next_step + 1;
                step_states[frame.next_step] = ProgramStepState::Entered;
                ++step_visits[frame.next_step];
            }

            const auto& step = steps()[frame.next_step++];
            current_line = step.line;
            frame.trace_step = ++executed_steps;
            begin_visit(false);

            if (executed_steps > script.execution_budget) {
                fail(step, "Run exceeds the configured " + to_string(script.execution_budget) + "-step execution budget.");
                return;
            }
        }

        frame.evaluation.cursor = 0;
        frame.call = nullptr;
        const auto& step = steps()[frame.next_step - 1];
        const bool returning = step.action == ProgramAction::Return;
        execute_step(step);

        if (!returning) {
            frame.evaluation = {};
        }
    }

    void execute_step(const ProgramStep& step) {
        const auto evaluate_argument = [this](const auto& expression, const string& prefix) {
            if (!input_observer || prefix.empty()) {
                return evaluate_input(expression);
            }

            return evaluate_input(expression, [&](const string& path, const auto& input, const auto& value) {
                input_observer(prefix + path, input, value);
            });
        };

        switch (step.action) {
            case ProgramAction::Insert:
            case ProgramAction::Webhook: {
                const auto result = operations->output(step, evaluate_argument);

                if (!result) {
                    fail(step, result.error());
                    return;
                }

                record_value("output", *result, "string");
                schedule(0);
                return;
            }
            case ProgramAction::Query:
                operations->storage->query(step.expression, step.maximum_items, step.line, step.newest_first);
                querying = true;
                schedule(1);
                return;
            case ProgramAction::Temporal: {
                auto value = operations->observe(step, evaluate_argument);
                store_value(step, std::move(value));
                return;
            }
            case ProgramAction::Break:
            case ProgramAction::Continue: {
                const auto end = steps()[step.jump].jump;

                if (step.action == ProgramAction::Break) {
                    leave_loop();
                    skip_to(end);
                } else {
                    skip_to(end - 1);
                }

                schedule(0);
                return;
            }
            case ProgramAction::Call: {
                const auto result = evaluate_input(*step.input);
                fail(step, result ? "Expected a function without a result." : result.error());
                return;
            }
            case ProgramAction::Return: {
                if (!step.input) {
                    resume_caller(step);
                    return;
                }

                auto value = evaluate_input(*step.input);

                if (!value || !program_input_matches(*value, frame.function->result)) {
                    fail(step, value ? "Function returned the wrong type." : value.error());
                    return;
                }

                resume_caller(step, std::move(*value));
                return;
            }
            case ProgramAction::Minecraft:
                update_interface(step);
                return;
            case ProgramAction::Show:
                show(step);
                return;
            case ProgramAction::NetworkDelay:
                configure_network_delay(step);
                return;
            case ProgramAction::While:
                begin_while(step);
                return;
            case ProgramAction::EndWhile:
                frame.next_step = step.jump;
                schedule(0);
                return;
            case ProgramAction::Repeat:
                frame.loops.push_back({frame.next_step - 1, {}, {}, {}});
                schedule(0);
                return;
            case ProgramAction::ForEach:
                begin_loop(step);
                return;
            case ProgramAction::EndForEach:
                end_loop(step);
                return;
            case ProgramAction::Store:
                store_variable(step);
                return;
            case ProgramAction::Send:
                send_packet(step);
                return;
            case ProgramAction::Packet:
                declare_packet(step);
                return;
            case ProgramAction::Set:
            case ProgramAction::SetValue:
                edit_template(step);
                return;
            case ProgramAction::Capture:
                capture_field(step);
                return;
            case ProgramAction::If:
                choose_branch(step);
                return;
            case ProgramAction::Else:
                skip_to(step.jump);
                schedule(0);
                return;
            case ProgramAction::Replace:
                replace_next(step);
                return;
            case ProgramAction::CapturePacket:
                capture_packet(step);
                return;
            case ProgramAction::Wait:
                waiting_for_delay = true;
                schedule(step.wait_ms);
                return;
            case ProgramAction::Await:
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
                ProgramStep step;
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
        const ProgramStep empty;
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

        if (!frame.function && pending_event) {
            accept_event();
            return;
        }

        if (!frame.function && supplied_event && !supplied_event->invoked && frame.next_step == script.handlers.front().begin) {
            const auto& handler = script.handlers.front();
            current_line = handler_line = handler.line;
            if (trace && trace->invocation && !trace->handler) {
                writable_trace().handler = handler.line;
                frame.trace_step = 0;
                begin_visit(false);
                record_value("event", frame.inputs.at(handler.name), "object");
            }
            const auto accepted = supplied_event->filtered ? expected<bool, string>{false} : event_matches(handler, *supplied_event);

            if (!accepted) {
                ProgramStep site;
                site.line = handler.line;
                fail(site, accepted.error());
                return;
            }

            frame.call = nullptr;
            frame.evaluation = {};

            if (!*accepted) {
                if (auto* visit = open_visit()) {
                    visit->route = ProgramVisit::Route::False;
                }
                supplied_event->filtered = 1;
                skip_to(handler.end);
                complete_execution();
                return;
            }

            supplied_event->invoked = 1;
        }

        if (!frame.function && events && frame.next_step == invocation_end && !frame.call) {
            finish_invocation();
            return;
        }

        if (frame.next_step == steps().size() && !frame.call) {
            if (frame.function) {
                if (frame.function->result.empty()) {
                    resume_caller(previous);
                } else {
                    fail(previous, "Function did not return a value.");
                }

                return;
            }

            complete_execution();
            return;
        }

        execute_next_step();
    }

    ProgramTraceEntry preview_value(const string& kind, const nlohmann::json& value, const string& type, const string& path = {}, const string& error = {}) {
        auto entry = ProgramTraceEntry::preview(value, type, error);
        entry.line = current_line;
        entry.step = trace && trace->invocation ? frame.trace_step : executed_steps;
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

    ProgramTrace& writable_trace() {
        if (trace.use_count() > 1) {
            trace = std::make_shared<ProgramTrace>(*trace);
        }

        return *trace;
    }

    ProgramVisit* open_visit() {
        if (!trace || trace->visits.empty() || trace->omitted_visits || trace->visits.back().outcome != ProgramVisit::Outcome::Entered) {
            return nullptr;
        }
        return &writable_trace().visits.back();
    }

    void begin_visit(bool resumed) {
        if (!trace || !trace->invocation) {
            return;
        }
        if (auto* visit = open_visit()) {
            visit->outcome = ProgramVisit::Outcome::Completed;
        }
        auto& current = writable_trace();
        if (current.visits.size() >= ProgramTrace::maximum_visits) {
            ++current.omitted_visits;
            return;
        }
        auto& visit = current.visits.emplace_back();
        visit.line = current_line;
        visit.step = frame.trace_step;
        visit.caller = callers.empty() ? 0 : callers.back().trace_step;
        visit.iteration = frame.loops.empty() ? 0 : frame.loops.back().index + 1;
        if (!frame.loops.empty() && steps()[frame.loops.back().start].action == ProgramAction::While) {
            --visit.iteration;
        }
        visit.first_value = current.entries.size();
        visit.resumed = resumed;
    }

    void keep_candidate() {
        if (!before_filter) {
            return;
        }
        if (previous_traces.size() == ProgramTrace::maximum_previous) {
            previous_traces.erase(previous_traces.begin());
        }
        previous_traces.push_back(std::move(before_filter));
    }

    void append_trace(ProgramTraceEntry entry) {
        writable_trace().append(std::move(entry));
    }

    void record_value(const string& kind, const nlohmann::json& value, const string& type, const string& path = {}, const string& error = {}) {
        if (trace) {
            append_trace(preview_value(kind, value, type, path, error));
        }
    }

    void record_expression(const string& path, const nlohmann::json& expression, const expected<nlohmann::json, string>& value) {
        string type;
        if (expression.contains("operation")) {
            if (const auto* operation = native_library_operation(expression.at("operation").get_ref<const string&>())) {
                type = operation->result;
            }
        } else if (expression.contains("invoke")) {
            type = script.functions.at(expression.at("invoke").get_ref<const string&>()).result;
        }

        if (type.empty() && expression.contains("type") && expression.at("type").is_string()) {
            type = expression.at("type").get<string>();
            if (expression.contains("collection") && expression.contains("valueType")) {
                const auto output = program_collection_type(expression.at("collection").get<string>(), type, expression.at("valueType").get<string>());
                type = output ? *output : "auto";
            }
        }

        if (expression.is_array() || expression.contains("list")) {
            type = "list";
        } else if ((type.empty() || type == "auto") && value) {
            type = program_input_type(*value);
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

    std::expected<nlohmann::json, string> evaluate_input(const nlohmann::json& expression, const ProgramInputObserver& observer = {}) {
        work.permission = permission;

        return evaluate_program_input(
            expression, frame.inputs, false, observer ? observer : input_observer, [this](const nlohmann::json& reference) -> std::expected<nlohmann::json, string> {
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

                auto value = program_entity_value(*entity);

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

        if (!program_entity_reference(reference)) {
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

            return current.can_process_spatial_event(binding->protocol_generation) && program_accepts_observation_session(script);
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
                } catch (ProgramEvaluation::Call& call) {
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

    void fail(const ProgramStep& step, const string& reason, bool operation_failure = true) {
        if (permission && !permission->load()) {
            stop();
            return;
        }

        if (!failure_line) {
            failure_line = operation_failure ? step.line : 0;
        }
        finish_execution(Phase::Failed, &reason);
        status = step.line ? "failed at line " + to_string(step.line) : "failed";
        status += ": " + reason;

        string message = "Script " + status;
        if (!message.ends_with('.')) {
            message += '.';
        }

        if (session) {
            message += " Previously queued sends and staged replacements are not undone.";
        }

        emit(message);
    }

    void finish_wait(string outcome, nlohmann::json packet = {}, uint64_t lost = 0) {
        const auto& step = steps()[frame.next_step - 1];

        if (permission && !permission->load()) {
            stop();
            return;
        }

        if (!current_session() || (event_state && !event_state->available())) {
            fail(step, "The session, protocol generation or observed target changed during the wait.");
            return;
        }

        if (!step.recover_wait && lost) {
            fail(step, to_string(lost) + " packet observations were lost during the wait.");
            return;
        }

        if (!step.recover_wait && outcome == "timeout") {
            failure_line = current_line;
            finish_execution(Phase::TimedOut);
            status = "timed out at line " + to_string(current_line);
            emit("Script " + status + ". No later steps will run.");
            return;
        }

        if (step.recover_wait) {
            nlohmann::json result{{"status", outcome}, {"lost", lost}, {"candidates", wait_candidates}};

            if (outcome == "matched") {
                result["packet"] = std::move(packet);
            }

            packet = std::move(result);
        }

        if (!step.name.empty()) {
            if (auto retained = retain_input(step.name, std::move(packet)); !retained) {
                fail(step, retained.error());
                return;
            }

            if (step.scope_end) {
                frame.locals.push_back(frame.next_step - 1);
            }
        }

        phase = Phase::Running;
        cancel_timer();
        status = "running";

        if (outcome == "matched") {
            outcome += " original packet sequence " + to_string(frame.matched_sequence);
        } else if (lost) {
            outcome += " " + to_string(lost) + " packet observations";
        }

        if (emit("Script line " + to_string(step.line) + ": " + outcome + ".")) {
            schedule(0);
        }
    }

    void observe(uint64_t number, const PlayPacketEvent& event) {
        const bool same_session = binding && number == session && event.session_id == binding->identity;
        const bool same_binding = same_session &&
            event.protocol_generation == binding->protocol_generation &&
            event.original.context.protocol_version == binding->protocol &&
            event.original.context.state == binding->state;
        bool stale = false;

        if (same_binding && active()) {
            lost_observations += event.dropped_events_before;

            if (event.origin == PlayPacketOrigin::Received && event.sequence) {
                stale = event.sequence <= last_received_sequence;
                last_received_sequence = std::max(last_received_sequence, event.sequence);
            }

            if (events && !preparing && !draining && !drain_requested) {
                const bool recovering = phase == Phase::AwaitingPacket && steps()[frame.next_step - 1].recover_wait;
                events->observe(event, recovering);
                wake_events();
            }
        }

        if (same_session && event.delivery) {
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
                        ProgramStep step;
                        step.line = current_line;
                        fail(step, "A queued script packet failed to write. " + write_error);
                        return;
                    }
                }
            }
        }

        if (phase != Phase::AwaitingPacket || number != session || (binding && !same_binding)) {
            return;
        }

        if (event.dropped_events_before) {
            finish_wait("lost", {}, event.dropped_events_before);
            return;
        }

        if (std::chrono::steady_clock::now() >= deadline) {
            finish_wait("timeout");
            return;
        }

        if (
            stale ||
            event.injected ||
            event.delivery ||
            event.interception ||
            event.decode_error ||
            event.replay_of ||
            event.draft_id ||
            (binding && event.origin != PlayPacketOrigin::Received)
        ) {
            return;
        }

        const auto& step = steps()[frame.next_step - 1];
        const auto& original = event.original;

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

        nlohmann::json packet;

        if (!step.name.empty() || step.filter) {
            if (original.name && original.name->size() > 256) {
                fail(step, "Packet name exceeds 256 bytes.");
                return;
            }

            auto value = program_packet_value(event);

            if (!value) {
                fail(step, value.error());
                return;
            }

            packet = std::move(*value);
        }

        ++wait_candidates;

        if (step.filter) {
            work.permission = permission;
            work.charge(32 + original.payload.size());
            frame.inputs.emplace("@candidate", std::move(packet));
            const auto result = evaluate_program_input(*step.filter, frame.inputs, false, condition_observer(), {}, {}, nullptr, &work);
            packet = std::move(frame.inputs.extract("@candidate").mapped());

            if (!result || !result->is_boolean()) {
                fail(step, result ? "The packet predicate must return a boolean." : result.error());
                return;
            }

            if (!result->get<bool>()) {
                return;
            }
        }

        if (!step.recover_wait && original.payload.size() <= MAXIMUM_SCRIPT_BYTES) {
            frame.matched_packet = MinecraftPacket{original.identifier, original.payload};
        }

        frame.matched_context = original.context;
        frame.matched_sequence = event.sequence;
        finish_wait("matched", std::move(packet));
    }

    void await_packet(const ProgramStep& step) {
        frame.matched_packet.reset();
        wait_candidates = 0;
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

            self->dispatch_callback([&] { self->finish_wait("timeout"); });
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
            status = "interception enabled: " + to_string(replaced) + " decisions staged; socket writes and acceptance unconfirmed";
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
            fail(step, "Replacement timed out; rule disabled.");
        }
    }

    void replace_next(const ProgramStep& step) {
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
            status = "continuous interception enabled. Stop disables future decisions";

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
        if (begin < end) {
            if (auto* visit = open_visit()) {
                visit->skip_begin = steps()[begin].line;
                visit->skip_end = steps()[end - 1].line;
            }
        }
        if (frame.function) {
            return;
        }

        for (size_t index = begin; index < end; ++index) {
            if (step_states[index] != ProgramStepState::Entered) {
                step_states[index] = ProgramStepState::Skipped;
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

    void choose_branch(const ProgramStep& step) {
        const auto result = input_condition(*step.input);

        if (!result) {
            fail(step, result.error());
            return;
        }

        record_value("condition", *result, "boolean");

        if (auto* visit = open_visit()) {
            visit->route = *result ? ProgramVisit::Route::True : ProgramVisit::Route::False;
        }
        if (!*result) {
            skip_to(step.jump);
        } else if (step.jump && steps()[step.jump - 1].action == ProgramAction::Else) {
            mark_skipped(step.jump, steps()[step.jump - 1].jump);
        }

        if (frame.function || emit("Script line " + to_string(step.line) + ": condition " + (*result ? "true" : "false") + ".")) {
            schedule(0);
        }
    }

    void declare_packet(const ProgramStep& step) {
        if (template_bytes() + step.packet.payload.size() > MAXIMUM_SCRIPT_BYTES) {
            fail(step, "Template payload budget exceeded.");
            return;
        }

        frame.templates[step.name] = {step.packet, step.direction};

        schedule(0);
    }

    void capture_packet(const ProgramStep& step) {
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

    void store_variable(const ProgramStep& step) {
        auto value = evaluate_input(*step.input);

        if (!value || (step.field != "auto" && !program_input_matches(*value, step.field))) {
            fail(step, value ? "Run variable input differs from its declared type." : value.error());
            return;
        }

        store_value(step, std::move(*value));
    }

    void store_value(const ProgramStep& step, nlohmann::json result) {
        const auto key = "state:" + step.name;

        if (step.field == "auto" && frame.inputs.contains(key)) {
            const auto previous_type = program_input_type(frame.inputs.at(key).at("value"));

            if (previous_type != program_input_type(result)) {
                fail(step, "Assignment cannot change the variable type.");
                return;
            }
        }

        if (trace && trace->invocation && frame.inputs.contains(key)) {
            record_value("before " + step.name, frame.inputs.at(key).at("value"), step.field);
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

    void begin_loop(const ProgramStep& step) {
        auto items = evaluate_input(*step.input);

        if (!items || !program_input_matches(*items, "list")) {
            fail(step, items ? "For each requires a list." : items.error());
            return;
        }

        if (items->size() > step.maximum_items) {
            fail(step, "For each list exceeds its configured item limit. No loop body executed.");
            return;
        }

        if (step.field != "auto" && std::any_of(items->begin(), items->end(), [&](const auto& item) { return !program_input_matches(item, step.field); })) {
            fail(step, "For each list contains an incompatible element. No loop body executed.");
            return;
        }

        if (auto* visit = open_visit()) {
            visit->route = items->empty() ? ProgramVisit::Route::Done : ProgramVisit::Route::Body;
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

    void begin_while(const ProgramStep& step) {
        const auto result = input_condition(*step.input);

        if (!result) {
            fail(step, result.error());
            return;
        }

        record_value("condition", *result, "boolean");

        const auto start = frame.next_step - 1;

        const bool entered = !frame.loops.empty() && frame.loops.back().start == start;

        if (auto* visit = open_visit()) {
            visit->route = *result ? ProgramVisit::Route::Body : ProgramVisit::Route::Done;
        }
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

    void end_loop(const ProgramStep& step) {
        auto& loop = frame.loops.back();
        const auto& start = steps()[loop.start];
        const bool repeat = start.action == ProgramAction::Repeat;
        const auto count = repeat ? start.maximum_items : loop.items.size();

        if (auto* visit = open_visit()) {
            visit->route = loop.index + 1 < count ? ProgramVisit::Route::Body : ProgramVisit::Route::Done;
        }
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

    void capture_field(const ProgramStep& step) {
        if (!frame.matched_packet) {
            fail(step, "No matched packet within the 64 KiB capture limit.");
            return;
        }

        const auto value = capture_program_value(*frame.matched_packet, frame.matched_context, step.expression);

        if (!value) {
            fail(step, value.error());
            return;
        }

        store_value(step, *value);
    }

    void edit_template(const ProgramStep& step) {
        auto& target = frame.templates.at(step.name);
        string expression = step.expression;

        if (step.action == ProgramAction::SetValue) {
            const auto value = input_number(*step.input);

            if (!value) {
                fail(step, value.error());
                return;
            }

            expression = step.field + "=" + program_number_text(*value);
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

    void track_interface(const InterfaceReceipt& receipt) {
        queued += receipt.sequences.size();
        invocation_packets += receipt.sequences.size();
        for (const auto sequence : receipt.sequences) {
            deliveries.emplace(sequence, std::nullopt);
        }

        if (!receipt.notice.empty() && interface_notices.insert(receipt.notice).second) {
            emit(receipt.notice);
        }
    }

    void update_interface(const ProgramStep& step) {
        if (timer_menu && timer_menu->expired()) {
            track_interface({{}, "The timer's menu closed. This Minecraft update was skipped."});
            schedule(0);
            return;
        }

        nlohmann::json options = nlohmann::json::object();
        if (step.input) {
            auto value = evaluate_input(*step.input);
            if (!value) {
                fail(step, value.error());
                return;
            }
            options = std::move(*value);
        }

        if (menu_operation(step.name) || world_visual_operation(step.name) || step.name == "play_sound" || step.name == "stop_sound" || step.name == "particles" ||
            step.name == "set_time" || step.name == "set_weather") {
            const auto current = read_session(session);
            if (!current || current->world_sequence != effect_world || stale_world_event) {
                if (trace && trace->invocation) {
                    record_value("skipped", "The world changed.", "string");
                }
                track_interface({{}, "The world changed. Effects from the previous world were skipped."});
                schedule(0);
                return;
            }
        }

        if (!interface_owner) {
            static std::atomic<uint64_t> next_owner{1};
            interface_owner = next_owner++;
        }
        if (!permission) {
            permission = std::make_shared<std::atomic<bool>>(true);
        }

        const auto available = 64 - std::max(invocation_packets, deliveries.size());
        if (world_visual_operation(step.name) && options.contains("id") && options.at("id").is_string()) {
            record_value("visual", options.at("id"), "string");
        }
        const auto submitting = generation;
        InterfaceRequest request{interface_owner, step.name, std::move(options), permission, available};
        if (step.name == "open_menu" && events) {
            request.menu_click = [weak = weak_from_this(), executor = timer.get_executor(), submitting](MenuClick click) {
                if (weak.expired() || click.revision.expired()) {
                    return;
                }
                boost::asio::post(executor, [weak, submitting, click = std::move(click)] {
                    const auto self = weak.lock();
                    if (self && self->generation == submitting && self->active() && self->events &&
                        !self->preparing && !self->draining && !self->drain_requested) {
                        self->dispatch_callback([&] {
                            self->events->observe(click);
                            self->wake_events();
                        });
                    }
                });
            };
        }
        const auto result = minecraft(*binding, request);
        if (generation != submitting || phase != Phase::Running) {
            return;
        }
        if (!result) {
            fail(step, result.error());
            return;
        }

        if (auto* visit = open_visit()) {
            visit->queued = result->sequences.size();
            if (!result->notice.empty()) {
                record_value("notice", result->notice, "string");
            }
        }
        track_interface(*result);
        if (events && !result->opened_menu.expired()) {
            events->menu_opened(result->opened_menu);
            poll_events();
        }
        if (generation == submitting && phase == Phase::Running) {
            schedule(0);
        }
    }

    void send_packet(const ProgramStep& step) {
        MinecraftPacket packet = step.packet;
        PacketDirection direction = step.direction;

        if (!step.name.empty()) {
            const auto& target = frame.templates.at(step.name);
            packet = target.packet;
            direction = target.direction;
        }

        if (invocation_packets >= 64 || (events && deliveries.size() >= 64)) {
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
        ++invocation_packets;
        deliveries.emplace(*result, std::nullopt);
        if (auto* visit = open_visit()) {
            visit->queued = 1;
        }

        if (emit("Script line " + to_string(step.line) + ": send " + to_string(*result) + " queued for session " + to_string(session) + ". Minecraft acceptance is not confirmed.")) {
            schedule(SCRIPT_SEND_SPACING_MS);
        }
    }

    void wake_events() {
        if (!events->loss.empty()) {
            ProgramStep step;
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
            ProgramStep step;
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
                ProgramStep step;
                step.line = view.line;
                fail(step, view.failure);
                return;
            }
        }

        const auto wake = events->poll(ProgramEvents::Clock::now());

        wake_events();

        event_timer.expires_at(wake);
        event_timer.async_wait([self = shared_from_this(), generation = generation](const error_code& error) {
            if (!error && self->active() && generation == self->generation) {
                self->dispatch_callback([&] { self->poll_events(); });
            }
        });
    }

    expected<bool, string> matches_target(const ProgramHandler& handler, const nlohmann::json& reference, ProgramEventStats& stats) {
        auto target = evaluate_input(*handler.target);

        if (!target) {
            return unexpected(target.error());
        }

        if (target->is_number_integer()) {
            return *target == reference.at("entityId");
        }

        if (program_entity_reference(*target)) {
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

    expected<bool, string> bind_event(ProgramEvents::Pending& item, const ProgramHandler& handler) {
        auto& event = item.event;
        nlohmann::json value;

        if (const auto current = interface_program && read_session ? read_session(session) : std::nullopt) {
            effect_world = current->world_sequence;
            stale_world_event = !item.tick && !item.click && event_sequence(event) < effect_world;
        }
        if (item.click) {
            value = item.click->value;
        } else if (item.tick) {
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
            value["observationEpoch"] = to_string(item.epoch);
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

    ProgramInputObserver condition_observer() const {
        if (!input_observer) {
            return {};
        }

        return [this](const string& path, const auto& expression, const auto& value) {
            input_observer("/condition" + path, expression, value);
        };
    }

    expected<bool, string> event_matches(const ProgramHandler& handler, ProgramEventStats& stats) {
        frame.evaluation.cursor = 0;

        if (handler.target && !target_checked) {
            const auto& reference = frame.inputs.at(handler.name).at("entity");
            const auto matches = matches_target(handler, reference, stats);

            if (!matches || !*matches) {
                return matches;
            }

            target_checked = true;
            frame.evaluation = {};
        }

        if (!handler.filter) {
            return true;
        }

        const auto result = evaluate_input(*handler.filter, condition_observer());

        if (!result || !result->is_boolean()) {
            return unexpected(result ? "The event filter must return a boolean." : result.error());
        }

        return result->get<bool>();
    }

    void finish_invocation() {
        if (!event_state->values || events->busy) {
            release_locals();
            auto committed = std::make_shared<const ProgramInputs>(retained_variables());

            if (permission && !permission->load()) {
                stop();
                return;
            }

            event_state->values = std::move(committed);
            events->busy = false;
            if (trace && trace->invocation) {
                if (auto* visit = open_visit()) {
                    visit->outcome = ProgramVisit::Outcome::Completed;
                }
                writable_trace().finished = true;
            }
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
        invocation_packets = 0;
        work = {};
        source_step = 0;
        step_states.assign(script.steps.size(), ProgramStepState::Pending);
        step_visits.assign(script.steps.size(), 0);
        frame.inputs = arguments;
        frame.inputs.insert(event_state->values->begin(), event_state->values->end());

        for (const auto& [key, value] : frame.inputs) {
            frame.input_bytes += key.size() + value.dump().size();

            if (program_entity_reference(value)) {
                bound_inputs.emplace(key, value);
            }
        }

        if (trace && trace->invocation) {
            before_filter = std::move(trace);
            trace = std::make_shared<ProgramTrace>();
            trace->invocation = before_filter->invocation + 1;
            trace->handler = handler.line;
            trace->elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - trace_start).count();
            begin_visit(false);
        }
        const auto bound = bind_event(*item, handler);

        if (!bound) {
            ProgramStep step;
            step.line = handler.line;
            fail(step, bound.error());
            return;
        }

        if (!*bound) {
            if (before_filter) {
                trace = std::move(before_filter);
            }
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
        const auto accepted = event_matches(handler, events->stats[pending_event->index]);

        if (!accepted) {
            ProgramStep step;
            step.line = handler.line;
            fail(step, accepted.error());
            return;
        }

        frame.evaluation = {};
        frame.call = nullptr;

        if (*accepted && (!pending_event->click || !pending_event->click->revision.expired()) &&
            (handler.menu.empty() || !pending_event->opening.expired())) {
            if (!handler.menu.empty()) {
                timer_menu = pending_event->opening;
            }
            if (before_filter) {
                keep_candidate();
                record_value("event", frame.inputs.at(handler.name), "object");
            }
            if (operations) {
                operations->event(*pending_event, handler, frame.inputs.at(handler.name));
            }

            events->started(*pending_event);
            frame.next_step = handler.begin;
            invocation_end = handler.end;
            status = "running";
        } else {
            if (before_filter) {
                trace = std::move(before_filter);
            }
            events->busy = false;
            ++events->stats[pending_event->index].filtered;
        }

        pending_event.reset();
        schedule(0);
    }

    ProgramInputs retained_variables() const {
        ProgramInputs values;

        for (size_t i = 0; i < script.handlers.front().begin; ++i) {
            const auto key = "state:" + script.steps[i].name;
            values.emplace(key, frame.inputs.at(key));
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
                    ProgramStep failed;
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

        if (permission && !permission->load()) {
            stop();
            return;
        }

        if (supplied_event || !session) {
            ProgramInputs values;

            for (const auto& [key, value] : frame.inputs) {
                if (key.starts_with("state:")) {
                    values.emplace(key, value);
                }
            }

            result_values = std::make_shared<const ProgramInputs>(std::move(values));
        }

        if (event_state) {
            auto committed = std::make_shared<const ProgramInputs>(retained_variables());
            const std::lock_guard lock(event_state->commit_mutex);

            if (event_state->available()) {
                event_state->values = std::move(committed);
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

    void configure_network_delay(const ProgramStep& step) {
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
            status = current_line ? "failed at line " + to_string(current_line) : "failed";
            status += ": host execution failure: ";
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
    std::unique_ptr<ProgramEvents> events;
    ProgramInputs arguments;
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
    Interface minecraft;
    uint64_t interface_owner = 0;
    uint64_t effect_world = 0;
    bool stale_world_event = false;
    bool interface_program = false;
    size_t invocation_packets = 0;
    std::set<string> interface_notices;
    FunctionFrame frame;
    std::vector<FunctionFrame> callers;
    std::optional<ProgramEvents::Pending> pending_event;
    std::optional<std::weak_ptr<const std::string>> timer_menu;
    std::optional<ProgramEventStats> supplied_event;
    bool target_checked = false;
    ExecutionPermission permission;

    std::optional<SessionSnapshot> binding;
    Program script;
    ProgramInputs bound_inputs;
    std::shared_ptr<ProgramEventState> event_state;
    std::optional<ProgramSpatialInvocation> spatial_binding;
    std::optional<ProgramBlockInvocation> block_binding;
    bool recorded = false;
    bool record_values = false;

    std::shared_ptr<ProgramTrace> trace;
    std::shared_ptr<ProgramTrace> before_filter;
    std::vector<std::shared_ptr<const ProgramTrace>> previous_traces;
    std::chrono::steady_clock::time_point trace_start;
    std::shared_ptr<const ProgramShownValues> shown_values;
    std::shared_ptr<ProgramOutput> output_history;
    ProgramInputObserver input_observer;
    std::shared_ptr<const ProgramInputs> result_values;

    ProgramWork work;
    size_t executed_steps = 0;
    size_t failure_line = 0;
    bool waiting_for_delay = false;

    uint64_t wait_candidates = 0;
    uint64_t lost_observations = 0;
    uint64_t last_received_sequence = 0;

    uint64_t session = 0;
    uint64_t generation = 0;
    uint64_t run_id = 0;

    size_t source_step = 0;
    std::vector<ProgramStepState> step_states;
    std::vector<size_t> step_visits;
    size_t current_line = 0;

    size_t queued = 0;
    size_t replaced = 0;
    std::map<uint64_t, std::optional<bool>> deliveries;
    string write_error;

    Phase phase = Phase::Idle;
    std::chrono::steady_clock::time_point deadline;
    string status = "idle";
};

expected<nlohmann::json, string> ProgramRunner::State::prepare_event_input(const ProgramRegion* region_definition, const SessionSnapshot& binding, const ProgramEventInvocation& event, string_view source, bool metadata) const {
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
            {"region", program_region_value(region)},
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
            {"region", program_region_value(observed.region)},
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
        auto value = program_packet_value(event.packet);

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

    if (event.spatial || event.block) {
        packet["observationEpoch"] = "0";
    }
    retained.binding = binding;

    return packet;
}

ProgramRunner::ProgramRunner(io_context& context, Send send, std::function<void(string)> output, Replace replace, CancelReplacement cancel, Session session, Entity entity, World world, NetworkDelay network_delay, Entities entities, Interface minecraft)
    : state(std::make_shared<State>(context, std::move(send), std::move(output), std::move(replace), std::move(cancel), std::move(session), std::move(entity), std::move(world), std::move(network_delay), std::move(entities), std::move(minecraft))) {
}

ProgramRunner::~ProgramRunner() {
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

string ProgramRunner::run(uint64_t session, std::int32_t protocol_version, string_view source, const ProgramEventInvocation* event, ExecutionPermission permission, const ProgramInputs& bound_inputs, const ProgramAccess& access, ProgramStart start) {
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

    const Program* script;
    std::optional<Program> parsed;

    if (event &&
        event->state &&
        event->state->source == source &&
        event->state->program) {
        script = &*event->state->program;
    } else {
        auto checked = parse_program(source);
        if (!checked) {
            return checked.error();
        }
        parsed = std::move(*checked);
        if (!parsed->protocol_version) {
            parsed->protocol_version = protocol_version;
        }
        script = &*parsed;
    }

    if (script->protocol_version != protocol_version) {
        return "Script protocol " + to_string(script->protocol_version) + " does not match session protocol " + to_string(protocol_version) + ".";
    }

    if (!session && program_requires_session(*script)) {
        return "This workflow reads live state or uses packet operations. Choose a compatible Minecraft connection.";
    }

    const bool uses_interface = find_program_step(*script, [](const auto& step) { return step.action == ProgramAction::Minecraft; }) != nullptr;
    if (uses_interface && !state->minecraft) {
        return "Choose a live Minecraft connection that supports client interface updates.";
    }

    const auto checked_inputs = validate_program_inputs(*script, bound_inputs);

    if (!checked_inputs) {
        return checked_inputs.error();
    }

    ProgramInputs resolved;
    if (!script->input_defaults.empty()) {
        resolved = bound_inputs;
        resolved.insert(script->input_defaults.begin(), script->input_defaults.end());
    }
    const auto& supplied = script->input_defaults.empty() ? bound_inputs : resolved;

    if (!session && program_inputs_require_session(supplied)) {
        return "Live target inputs require their original Minecraft connection.";
    }

    const auto* region = script->single_region();

    if (
        event &&
        (script->handlers.size() != 1 ||
            script->handlers.front().kind == ProgramEventKind::MenuClick ||
            script->handlers.front().kind == ProgramEventKind::Timer ||
            script->handlers.front().kind == ProgramEventKind::Entity ||
            script->sends ||
            (script->handlers.front().state == ProtocolState::Play && !program_accepts_observation_session(*script)))
    ) {
        return "Supply evidence only to a single observation handler.";
    }

    if (event && (bool(region) != (event->spatial.has_value() || event->block.has_value()) ||
            (event->spatial && event->block) || (region && region->block_event() != event->block.has_value()))) {
        return "The event input does not match this workflow trigger.";
    }

    std::optional<SessionSnapshot> binding;

    if (session) {
        binding = state->read_session ? state->read_session(session) : std::nullopt;

        if (!binding ||
            binding->number != session ||
            binding->protocol != protocol_version ||
            (uses_interface && (!binding->ready || !binding->encrypted || !binding->inspecting || binding->identity.empty())) ||
            (event ? !event->eligible_session(*binding) :
                !script->handlers.empty() ? binding->state != script->handlers.front().state ||
                    (!binding->can_run_packet_handler() && !(binding->can_observe_entities() && program_accepts_observation_session(*script))) :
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
    bool selected = true;

    if (event) {
        auto prepared = state->prepare_event_input(region, *binding, *event, source);

        if (!prepared) {
            return prepared.error();
        }

        if (const auto budget = State::check_event_budget(script->handlers.front(), *prepared, *event->state, supplied); !budget) {
            return budget.error();
        }

        event_input = std::move(*prepared);

        if (!region) {
            const auto& packet = event->packet.original;
            selected = supplied_packet_matches(script->handlers.front(), packet.context, packet.identifier, packet.payload);
        }

        if (parsed) {
            auto& retained = *event->state;
            retained.source = source;
            retained.program = std::move(*parsed);
            script = &*retained.program;
        }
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
    state->interface_program = uses_interface;
    state->effect_world = binding ? binding->world_sequence : 0;
    state->stale_world_event = event && event_sequence(*event) < state->effect_world;
    state->binding = std::move(binding);
    state->spatial_binding = event ? event->spatial : std::nullopt;
    state->block_binding = event ? event->block : std::nullopt;
    state->recorded = false;
    state->record_values = access.observe_expressions;

    state->start_run(session, event ? *script : std::move(*parsed), event ? event->state : nullptr, std::move(event_input), supplied, start, selected);

    if (state->preparing) {
        return "Preparing program resources. No steps have run.";
    }

    return session ? "Script started for session " + to_string(session) + ". Stop cancels future steps."
                   : "Script started locally. No Minecraft connection is used.";
}

expected<void, string> ProgramRunner::validate_recorded(const Program& script) {
    if (script.input_types.size() != script.input_defaults.size()) {
        return unexpected("Offline packet tests cannot supply external inputs. Bind the inputs in a separate run.");
    }

    if (!script.datasets.empty() || !script.webhooks.empty() || !script.temporal.empty()) {
        return unexpected("Offline replay cannot access datasets, temporal history or webhooks.");
    }

    if (script.handlers.size() != 1 || script.handlers.front().kind != ProgramEventKind::Packet) {
        return unexpected("Offline testing requires a Packet event workflow; live world transitions are not reconstructed by replay.");
    }

    if ((script.handlers.front().filter && program_input_requires_live_state(*script.handlers.front().filter)) ||
        find_program_step(script, program_step_reads_live_state)) {
        return unexpected("Live entity state cannot be read during offline replay. Use a recorded snapshot instead.");
    }

    const auto* unsupported = find_program_step(script, [](const ProgramStep& step) {
        return step.action != ProgramAction::Show && !program_calculation(step.action);
    });

    if (unsupported) {
        return unexpected("Offline replay supports native values, state, conditions and loops only; unsupported action at line " + to_string(unsupported->line) + ". Nothing executed.");
    }

    return {};
}

expected<void, string> ProgramRunner::run_recorded(string_view source, const CaptureRecord& record, std::shared_ptr<ProgramEventState> retained, bool record_values) {
    if (state->active() || (state->operations && state->operations->pending())) {
        return unexpected("A calculation is already running.");
    }

    if (!retained ||
        !retained->available() ||
        retained->binding) {
        return unexpected("Offline replay requires its own valid retained-state lifetime.");
    }

    const Program* script = nullptr;
    std::optional<Program> parsed;
    if (retained->program && retained->source == source) {
        script = &*retained->program;
    } else {
        auto checked = parse_program(source);
        if (!checked) {
            return unexpected(checked.error());
        }
        parsed = std::move(*checked);
        if (!parsed->protocol_version) {
            parsed->protocol_version = record.context.protocol_version;
        }
        script = &*parsed;
    }

    if (!is_supported_interception_protocol(record.context.protocol_version) || script->protocol_version != record.context.protocol_version) {
        return unexpected("Offline replay requires a Packet event workflow with the recorded protocol version.");
    }

    if (const auto supported = validate_recorded(*script); !supported) {
        return supported;
    }

    auto packet = program_packet_value(record);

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

    if (const auto budget = State::check_event_budget(script->handlers.front(), *packet, *retained, script->input_defaults); !budget) {
        return budget;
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

    const bool selected = supplied_packet_matches(script->handlers.front(), record.context, record.original->identifier, *record.original->payload);

    state->start_run(0, *script, std::move(retained), std::move(*packet), script->input_defaults, ProgramStart::Immediate, selected);

    return {};
}

std::expected<bool, string> ProgramRunner::activate() {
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

string ProgramRunner::stop() {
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

void ProgramRunner::wait_for_outputs() {
    if (!state->active() && state->operations) {
        state->operations->wait_for_outputs();
    }
}

void ProgramRunner::drain() {
    if (state->events && state->active() && !state->preparing && !state->draining) {
        state->drain_requested = true;

        if (state->events->idle) {
            state->events->idle = false;
            state->schedule(0);
        }
    }
}

string ProgramRunner::status() const {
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

    if (state->lost_observations) {
        operations += " | lost observations=" + to_string(state->lost_observations);
    }

    if (state->events) {
        ProgramEventStats total;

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

ProgramPhase ProgramRunner::phase() const {
    return state->phase;
}

ProgramSnapshot ProgramRunner::snapshot() const {
    ProgramSnapshot result;
    result.lost_observations = state->lost_observations;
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
    result.trace = state->before_filter ? state->before_filter : state->trace;
    result.previous_traces = state->previous_traces;
    result.shown_values = state->shown_values;
    result.output = state->output_history;
    result.message = state->status;
    result.preparing = state->preparing;
    result.listening = state->events && state->active() && state->events->idle && !state->events->pending();

    const bool pending_operation = state->phase == ProgramPhase::AwaitingPacket ||
        state->phase == ProgramPhase::AwaitingReplacement ||
        state->waiting_for_delay || state->querying;

    if (state->active() &&
        pending_operation &&
        (!state->event_state || state->event_state->available()) &&
        state->current_session()) {
        result.active_source_line = state->current_line;
    }

    if (state->phase == ProgramPhase::Failed || state->phase == ProgramPhase::TimedOut) {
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
    } else if (state->supplied_event) {
        result.handlers.push_back(*state->supplied_event);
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

std::function<void(uint64_t, const PlayPacketEvent&)> ProgramRunner::observer() {
    return [weak = std::weak_ptr<State>(state)](uint64_t session, const PlayPacketEvent& event) {
        if (const auto locked = weak.lock()) {
            locked->dispatch_callback([&] { locked->observe(session, event); });
        }
    };
}

void ProgramRunner::observe_blocks(uint64_t session, const WorldBlockObservation& event) {
    if (state->events && state->active() && !state->preparing && state->binding && state->session == session &&
        event.session == state->binding->identity && event.protocol_generation == state->binding->protocol_generation &&
        event.protocol == state->binding->protocol) {
        state->dispatch_callback([&] {
            state->events->observe(event);
            state->wake_events();
        });
    }
}

std::function<void(uint64_t)> ProgramRunner::closed_observer() {
    return [weak = std::weak_ptr<State>(state)](uint64_t session) {
        if (const auto locked = weak.lock()) {
            locked->dispatch_callback([&] { locked->session_closed(session); });
        }
    };
}

}
