#include "control/ExperimentRunner.hpp"
#include "control/ExperimentValue.hpp"
#include "control/ExperimentFlow.hpp"
#include "protocol/play/PlayPacketDecoder.hpp"
#include "protocol/PacketFieldEditor.hpp"

#include <boost/asio/steady_timer.hpp>
#include <chrono>

namespace m1tmc {

using std::string;
using std::string_view;
using std::to_string;
using std::uint64_t;

struct ExperimentRunner::State : std::enable_shared_from_this<State> {
    State(boost::asio::io_context& context, Send send, std::function<void(string)> output, Replace replace, CancelReplacement cancel) : timer(context), send(std::move(send)), output(std::move(output)), replace(std::move(replace)), cancel(std::move(cancel)) {}

    void schedule(uint64_t milliseconds) {
        timer.expires_after(std::chrono::milliseconds(milliseconds));
        timer.async_wait([self = shared_from_this(), generation = generation](const boost::system::error_code& error) {
            if (error || !self->running || generation != self->generation) return;
            self->advance();
        });
    }

    void timeout() {
        awaiting = false;
        running = false;
        status = "timed out at line " + to_string(script.steps[index - 1].line);
        output("Script " + status + ". No later steps will run.");
    }

    void observe(uint64_t number, const PlayPacketEvent& event) {
        if (!running || !awaiting || number != session || event.injected || event.delivery || event.interception || event.decode_error || event.transform_error || event.apply_error) return;
        if (std::chrono::steady_clock::now() >= deadline) { timer.cancel(); timeout(); return; }
        const auto& step = script.steps[index - 1];
        const auto& packet = event.original;
        if (packet.context.protocol_version != 772 || packet.context.state != ProtocolState::Play || packet.context.direction != step.direction || packet.identifier != step.packet.identifier) return;
        if (!step.condition.empty()) {
            const auto edited = edit_packet_field({packet.identifier, packet.payload}, packet.context, step.condition);
            if (!edited || *edited != packet.payload) return;
        }
        matched_packet = packet.payload.size() <= 65536 ? std::optional<MinecraftPacket>{{packet.identifier, packet.payload}} : std::nullopt;
        matched_context = packet.context;
        matched_sequence = event.sequence;
        awaiting = false;
        timer.cancel();
        status = "running";
        output("Script line " + to_string(step.line) + ": matched original packet sequence " + to_string(event.sequence) + ".");
        schedule(0);
    }

    void fail(const ExperimentStep& step, const string& reason) {
        running = awaiting = false;
        status = "failed at line " + to_string(step.line) + ": " + reason;
        output("Script " + status + ". Previously queued sends and staged replacements are not undone.");
    }

    void replace_next(const ExperimentStep& step) {
        if (!replace || !cancel) { fail(step, "Replacement control is unavailable."); return; }
        const auto& target = templates.at(step.name);
        replacing = true;
        status = "waiting for replacement at line " + to_string(step.line);
        const auto generation_at_arm = generation;
        const auto index_at_arm = index;
        const auto armed = replace(session, target.first, target.second, step.wait_ms, [weak = weak_from_this(), generation_at_arm, index_at_arm](std::expected<uint64_t, string> result) {
            const auto self = weak.lock();
            if (!self || !self->running || !self->replacing || self->generation != generation_at_arm || self->index != index_at_arm) return;
            self->replacing = false;
            self->timer.cancel();
            const auto& current = self->script.steps[index_at_arm - 1];
            if (!result) { self->fail(current, result.error()); return; }
            ++self->replaced;
            self->status = "running";
            self->output("Script line " + to_string(current.line) + ": replacement staged for packet " + to_string(*result) + ". Socket write and Minecraft acceptance are not confirmed.");
            self->schedule(100);
        });
        if (!armed) { replacing = false; fail(step, armed.error()); return; }
        if (!replacing) return;
        timer.expires_after(std::chrono::milliseconds(step.wait_ms));
        timer.async_wait([self = shared_from_this(), generation_at_arm, index_at_arm](const boost::system::error_code& error) {
            if (error || !self->running || !self->replacing || self->generation != generation_at_arm || self->index != index_at_arm) return;
            self->replacing = false;
            self->cancel(self->session);
            self->fail(self->script.steps[index_at_arm - 1], "Replacement timed out; rule disarmed.");
        });
        output("Script " + status + ". Matching uses outgoing packets after automatic transforms.");
    }

    void advance() {
        if (index == script.steps.size()) {
            running = false;
            status = "completed";
            output("Script completed: " + to_string(queued) + " sends queued, " + to_string(replaced) + " replacements staged. Minecraft acceptance is not confirmed.");
            return;
        }
        const auto& step = script.steps[index++];
        if (step.action == ExperimentAction::Replace) { replace_next(step); return; }
        if (step.action == ExperimentAction::If) {
            const auto result = evaluate_experiment_condition(step.expression, variables);
            if (!result) { fail(step, result.error()); return; }
            output("Script line " + to_string(step.line) + ": condition " + (*result ? "true" : "false") + ".");
            if (!*result) index = step.jump;
            schedule(0);
            return;
        }
        if (step.action == ExperimentAction::Else) {
            index = step.jump;
            schedule(0);
            return;
        }
        if (step.action == ExperimentAction::CapturePacket) {
            if (!matched_packet) { fail(step, "No matched packet within the capture limit."); return; }
            if (matched_packet->payload.size() > 4096) { fail(step, "Captured template exceeds 4 KiB."); return; }
            std::size_t total = matched_packet->payload.size();
            for (const auto& [name, packet] : templates) if (name != step.name) total += packet.first.payload.size();
            if (total > 65536) { fail(step, "Template payload budget exceeded."); return; }
            templates[step.name] = {*matched_packet, matched_context.direction};
            output("Script line " + to_string(step.line) + ": template " + step.name + " captured original packet " + to_string(matched_sequence) + ", " + to_string(matched_packet->payload.size()) + " payload bytes. Nothing sent.");
            schedule(0);
            return;
        }
        if (step.action == ExperimentAction::Packet) {
            std::size_t total = step.packet.payload.size();
            for (const auto& [name, packet] : templates) total += packet.first.payload.size();
            if (total > 65536) { fail(step, "Template payload budget exceeded."); return; }
            templates[step.name] = {step.packet, step.direction};
            schedule(0);
            return;
        }
        if (step.action == ExperimentAction::Capture || step.action == ExperimentAction::Let) {
            const auto value = step.action == ExperimentAction::Let ? evaluate_experiment_value(step.expression, variables) : matched_packet ? capture_experiment_value(*matched_packet, matched_context, step.field) : std::expected<double, string>(std::unexpected("No matched packet within the 64 KiB capture limit."));
            if (!value) { fail(step, value.error()); return; }
            variables[step.name] = *value;
            output("Script line " + to_string(step.line) + ": " + step.name + "=" + format_experiment_value(*value));
            schedule(0);
            return;
        }
        if (step.action == ExperimentAction::Set || step.action == ExperimentAction::SetValue) {
            auto& target = templates.at(step.name);
            string expression = step.expression;
            if (step.action == ExperimentAction::SetValue) {
                const auto value = evaluate_experiment_value(expression, variables);
                if (!value) { fail(step, value.error()); return; }
                expression = step.field + "=" + format_experiment_value(*value);
            }
            const PacketContext context{772, ProtocolState::Play, target.second};
            const auto edited = edit_packet_field(target.first, context, expression);
            if (!edited) { fail(step, edited.error()); return; }
            std::size_t total = 0;
            for (const auto& [name, packet] : templates) total += packet.first.payload.size();
            if (edited->size() > 4096 || total - target.first.payload.size() + edited->size() > 65536) { fail(step, "Template payload budget exceeded."); return; }
            if (!decode_typed_play_packet({target.first.identifier, *edited}, context)) { fail(step, "Known packet payload failed validation."); return; }
            target.first.payload = *edited;
            schedule(0);
            return;
        }
        if (step.await_ms) {
            matched_packet.reset();
            awaiting = true;
            status = "waiting at line " + to_string(step.line);
            deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(*step.await_ms);
            timer.expires_at(deadline);
            timer.async_wait([self = shared_from_this(), generation = generation, index = index](const boost::system::error_code& error) {
                if (!error && self->running && self->awaiting && generation == self->generation && index == self->index) self->timeout();
            });
            output("Script " + status + ": awaiting a future original packet for up to " + to_string(*step.await_ms) + " ms.");
            return;
        }
        if (step.wait_ms) { schedule(step.wait_ms); return; }
        const auto result = step.name.empty() ? send(session, step.packet, step.direction) : send(session, templates.at(step.name).first, templates.at(step.name).second);
        if (!result) {
            running = false;
            status = "failed at line " + to_string(step.line) + ": " + result.error();
            output("Script " + status + ". Previously queued sends and staged replacements are not undone.");
            return;
        }
        ++queued;
        output("Script line " + to_string(step.line) + ": send " + to_string(*result) + " queued for session " + to_string(session) + ". Minecraft acceptance is not confirmed.");
        schedule(100);
    }

    void stop() {
        running = false;
        awaiting = false;
        if (replacing && cancel) cancel(session);
        replacing = false;
        ++generation;
        timer.cancel();
        status = "stopped";
    }

    boost::asio::steady_timer timer;
    Send send;
    std::function<void(string)> output;
    Replace replace;
    CancelReplacement cancel;
    bool replacing = false;
    std::size_t replaced = 0;
    ExperimentScript script;
    ExperimentVariables variables;
    std::map<string, std::pair<MinecraftPacket, PacketDirection>> templates;
    std::optional<MinecraftPacket> matched_packet;
    PacketContext matched_context{};
    uint64_t matched_sequence = 0;
    uint64_t session = 0;
    uint64_t generation = 0;
    std::size_t index = 0;
    std::size_t queued = 0;
    bool running = false;
    bool awaiting = false;
    std::chrono::steady_clock::time_point deadline;
    string status = "idle";
};

ExperimentRunner::ExperimentRunner(boost::asio::io_context& context, Send send, std::function<void(string)> output, Replace replace, CancelReplacement cancel) : state(std::make_shared<State>(context, std::move(send), std::move(output), std::move(replace), std::move(cancel))) {}

ExperimentRunner::~ExperimentRunner() {
    state->stop();
    state->send = {};
    state->output = {};
    state->replace = {};
    state->cancel = {};
}

std::function<void(uint64_t, const PlayPacketEvent&)> ExperimentRunner::observer() {
    return [weak = std::weak_ptr<State>(state)](uint64_t session, const PlayPacketEvent& event) {
        if (const auto locked = weak.lock()) locked->observe(session, event);
    };
}

string ExperimentRunner::run(uint64_t session, string_view source) {
    if (!session) return "A positive session number is required.";
    if (state->running) return "A script is already running. Stop it before starting another.";
    const auto script = parse_experiment_script(source);
    if (!script) return script.error();
    return start(session, *script);
}

string ExperimentRunner::start(uint64_t session, const ExperimentScript& script) {
    state->variables.clear();
    state->templates.clear();
    state->matched_packet.reset();
    state->matched_sequence = 0;
    state->script = script;
    state->session = session;
    state->index = state->queued = state->replaced = 0;
    state->running = true;
    state->awaiting = false;
    state->status = "running";
    ++state->generation;
    state->schedule(0);
    return "Script started for session " + to_string(session) + ". Stop cancels future steps.";
}

string ExperimentRunner::stop() {
    if (!state->running) return "No script is running.";
    state->stop();
    return "Script stopped. Previously queued sends and staged replacements are not undone.";
}

string ExperimentRunner::status() const {
    return "Script " + state->status + " | session=" + to_string(state->session) + " | steps=" + to_string(state->index) + "/" + to_string(state->script.steps.size()) + " | queued=" + to_string(state->queued) + " | replaced=" + to_string(state->replaced);
}

}
