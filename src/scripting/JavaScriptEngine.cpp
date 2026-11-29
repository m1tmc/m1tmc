// SPDX-License-Identifier: MPL-2.0

#include "scripting/JavaScriptEngine.hpp"

#include "JavaScriptSources.hpp"
#include "protocol/StructuredPacketDecoder.hpp"

#include <algorithm>

namespace m1tmc {

using nlohmann::json;
using std::lock_guard;
using std::size_t;
using std::string;
using std::unexpected;
using Clock = std::chrono::steady_clock;

namespace {

string state_name(ProtocolState state) {
    switch (state) {
        case ProtocolState::Handshake:
            return "handshake";
        case ProtocolState::Status:
            return "status";
        case ProtocolState::Login:
            return "login";
        case ProtocolState::Configuration:
            return "configuration";
        case ProtocolState::Play:
            return "play";
    }

    return "unknown";
}

string origin_name(PlayPacketOrigin origin) {
    switch (origin) {
        case PlayPacketOrigin::Synthetic:
            return "synthetic";
        case PlayPacketOrigin::Received:
            return "received";
        case PlayPacketOrigin::Injected:
            return "injected";
    }

    return "unknown";
}

string direction_name(PacketDirection direction) {
    switch (direction) {
        case PacketDirection::ClientToServer:
            return "c2s";
        case PacketDirection::ServerToClient:
            return "s2c";
    }

    return "unknown";
}

json packet_fields(const std::vector<PacketField>& fields) {
    auto result = json::array();

    for (const auto& field : fields) {
        result.push_back({
            {"name", field.name},
            {"type", field.type},
            {"value", field.value},
            {"offset", field.offset},
            {"length", field.length},
            {"integer", field.integer ? json(std::to_string(*field.integer)) : json(nullptr)},
            {"children", packet_fields(field.children)}
        });
    }

    return result;
}

json decoded_packet(const PlayPacketEvent& event) {
    if (event.delivery || event.interception) {
        return nullptr;
    }

    const auto decoded = decode_packet_structure({event.original.identifier, event.original.payload}, event.original.context);
    string status;

    switch (decoded.status) {
        case StructuredDecodeStatus::Complete:
            status = "complete";
            break;
        case StructuredDecodeStatus::Partial:
            status = "partial";
            break;
        case StructuredDecodeStatus::Unknown:
            status = "unknown";
            break;
        case StructuredDecodeStatus::Malformed:
            status = "malformed";
            break;
    }

    if (event.decode_error) {
        status = "malformed";
    }

    return {
        {"status", status},
        {"consumed", decoded.consumed},
        {"message", decoded.message},
        {"fields", status == "malformed" ? json::array() : packet_fields(decoded.fields)}
    };
}

}

JavaScriptRuntime::State::Engine::Engine(State& owner)
    : owner(owner), modules(owner.limits.module_files, owner.limits.module_bytes, owner.limits.source_bytes) {
}

JavaScriptRuntime::State::Engine::~Engine() {
    fail_call("JavaScript call cancelled or runtime stopped.");
    call_value = Value{};
    value_encoder = Value{};
    if (runtime) {
        JS_SetHostPromiseRejectionTracker(runtime, nullptr, nullptr);
    }

    callbacks.clear();
    timers.clear();

    packet_handler = Value{};
    session_handler = Value{};
    loss_handler = Value{};
    entry_evaluation = Value{};
    rejections.clear();

    if (context) {
        JS_FreeContext(context);
    }
    if (runtime) {
        JS_FreeRuntime(runtime);
    }
}

JavaScriptRuntime::Result JavaScriptRuntime::State::Engine::initialize() {
    runtime = JS_NewRuntime();
    if (!runtime) {
        return unexpected("Could not allocate the JavaScript runtime.");
    }

    JS_SetMemoryLimit(runtime, owner.limits.memory_bytes);
    JS_SetMaxStackSize(runtime, owner.limits.stack_bytes);
    JS_SetCanBlock(runtime, false);
    JS_SetInterruptHandler(runtime, interrupt, this);
    JS_SetHostPromiseRejectionTracker(runtime, rejection, this);
    JS_SetModuleLoaderFunc2(runtime, normalize_module, load_module, check_import_attributes, this);

    context = JS_NewContext(runtime);
    if (!context) {
        return unexpected("Could not allocate a JavaScript context within the memory budget.");
    }

    JS_SetContextOpaque(context, this);

    Value global(context, JS_GetGlobalObject(context));
    Value api(context, JS_NewObject(context));
    Value packet_function(context, JS_NewCFunction(context, on_packet, "onPacket", 1));
    Value log_function(context, JS_NewCFunction(context, log, "log", 1));

    if (
        JS_IsException(api.get()) ||
        JS_IsException(packet_function.get()) ||
        JS_IsException(log_function.get()) ||
        JS_SetPropertyStr(context, api.get(), "onPacket", JS_DupValue(context, packet_function.get())) < 0 ||
        JS_SetPropertyStr(context, api.get(), "log", JS_DupValue(context, log_function.get())) < 0 ||
        JS_SetPropertyStr(context, global.get(), "m1tmc", JS_DupValue(context, api.get())) < 0
    ) {
        return unexpected(exception(context));
    }

    Value native(context, JS_NewObject(context));
    if (JS_IsException(native.get())) {
        return unexpected(exception(context));
    }

    const std::pair<const char*, JSCFunction*> functions[]{
        {"onPacket", on_packet},
        {"schedule", schedule},
        {"clear", clear_timer},
        {"lossEpoch", loss_epoch},
        {"expired", expired},
        {"runtimeStats", runtime_stats}
    };

    for (const auto& function : functions) {
        Value callable(context, JS_NewCFunction(context, function.second, function.first, 2));
        if (JS_IsException(callable.get()) || JS_SetPropertyStr(context, native.get(), function.first, JS_DupValue(context, callable.get())) < 0) {
            return unexpected(exception(context));
        }
    }

    const auto limits = json{{"packetWaits", owner.limits.packet_waits}, {"sessions", owner.limits.sessions}}.dump();
    Value configuration(context, JS_ParseJSON(context, limits.c_str(), limits.size(), "async limits"));
    Value bootstrap(context, JS_Eval(context, JAVASCRIPT_ASYNC_SOURCE.data(), JAVASCRIPT_ASYNC_SOURCE.size(), "m1tmc-async.js", JS_EVAL_TYPE_GLOBAL));
    if (JS_IsException(native.get()) || JS_IsException(configuration.get()) || JS_IsException(bootstrap.get())) {
        return unexpected(exception(context));
    }

    JSValue arguments[]{native.get(), configuration.get()};
    Value handlers(context, JS_Call(context, bootstrap.get(), JS_UNDEFINED, 2, arguments));
    if (JS_IsException(handlers.get())) {
        return unexpected(exception(context));
    }

    packet_handler = Value(context, JS_GetPropertyStr(context, handlers.get(), "packet"));
    session_handler = Value(context, JS_GetPropertyStr(context, handlers.get(), "session"));
    loss_handler = Value(context, JS_GetPropertyStr(context, handlers.get(), "loss"));
    if (JS_IsException(packet_handler.get()) || JS_IsException(session_handler.get()) || JS_IsException(loss_handler.get())) {
        return unexpected(exception(context));
    }

    return {};
}

JavaScriptRuntime::Result JavaScriptRuntime::State::Engine::load(const Task& task) {
    string filename = task.filename;
    const string* source = &task.source;

    if (task.from_file) {
        const auto entry = modules.open_entry(std::filesystem::path(task.filename));
        if (!entry) {
            return unexpected(entry.error());
        }

        filename = *entry;
        const auto contents = modules.read(filename);
        if (!contents) {
            return unexpected(contents.error());
        }

        source = *contents;
        deadline = Clock::now() + owner.limits.turn_time;
    }

    const bool module = std::filesystem::path(filename).extension() == ".mjs" || JS_DetectModule(source->c_str(), source->size());
    if (module) {
        Value compiled(context, JS_Eval(context, source->c_str(), source->size(), filename.c_str(), JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY));
        if (JS_IsException(compiled.get()) || !set_import_meta(compiled.get(), filename, true)) {
            return unexpected(exception(context));
        }

        entry_evaluation = Value(context, JS_EvalFunction(context, JS_DupValue(context, compiled.get())));
        if (JS_IsException(entry_evaluation.get())) {
            return unexpected(exception(context));
        }
    } else {
        Value result(context, JS_Eval(context, source->c_str(), source->size(), filename.c_str(), JS_EVAL_TYPE_GLOBAL));
        if (JS_IsException(result.get())) {
            return unexpected(exception(context));
        }
    }

    return jobs();
}

JavaScriptRuntime::Result JavaScriptRuntime::State::Engine::evaluate_call(const Task& task) {
    call_deadline = owner.clock() + owner.limits.call_timeout;

    value_encoder = Value(context, JS_Eval(context, JAVASCRIPT_VALUE_TRANSFER_SOURCE.data(), JAVASCRIPT_VALUE_TRANSFER_SOURCE.size(), "value-transfer.js", JS_EVAL_TYPE_GLOBAL));

    const auto expression = "(" + task.source + "\n)";
    Value function(context, JS_Eval(context, expression.c_str(), expression.size(), task.filename.c_str(), JS_EVAL_TYPE_GLOBAL));
    if (JS_IsException(value_encoder.get()) || JS_IsException(function.get())) {
        return unexpected(exception(context));
    }
    if (!JS_IsFunction(context, function.get())) {
        return unexpected("JavaScript implementation must evaluate to a function.");
    }

    Value input(context, JS_ParseJSON(context, task.input.c_str(), task.input.size(), "call-input.json"));
    if (JS_IsException(input.get())) {
        return unexpected(exception(context));
    }

    auto argument = input.get();
    call_value = Value(context, JS_Call(context, function.get(), JS_UNDEFINED, 1, &argument));
    if (JS_IsException(call_value.get())) {
        return unexpected(exception(context));
    }

    return jobs();
}

JavaScriptRuntime::Result JavaScriptRuntime::State::Engine::finish_call_if_ready() {
    if (!call_completion) {
        return {};
    }
    if (owner.clock() >= *call_deadline) {
        return unexpected("JavaScript call timeout exceeded.");
    }

    JSValueConst value = call_value.get();
    Value resolved;
    if (JS_IsPromise(value)) {
        const auto state = JS_PromiseState(context, value);
        if (state == JS_PROMISE_PENDING) {
            return {};
        }

        resolved = Value(context, JS_PromiseResult(context, value));
        if (state == JS_PROMISE_REJECTED) {
            JS_Throw(context, JS_DupValue(context, resolved.get()));
            return unexpected("JavaScript call rejected: " + exception(context));
        }

        value = resolved.get();
    }

    Value encoded(context, JS_Call(context, value_encoder.get(), JS_UNDEFINED, 1, &value));
    if (JS_IsException(encoded.get())) {
        return unexpected("Invalid JavaScript output: " + exception(context));
    }

    std::size_t length = 0;
    const auto release = [this](const char* text) {
        JS_FreeCString(context, text);
    };
    std::unique_ptr<const char, decltype(release)> transferred(JS_ToCStringLen(context, &length, encoded.get()), release);
    if (!transferred) {
        return unexpected("JavaScript output transfer failed: " + exception(context));
    }
    if (length > owner.limits.value_bytes) {
        return unexpected("JavaScript output exceeds the value byte limit.");
    }

    auto parsed = json::parse(transferred.get(), transferred.get() + length);
    {
        lock_guard lock(owner.mutex);
        if (owner.cancelled) {
            return unexpected("JavaScript call cancelled.");
        }
        if (owner.clock() >= *call_deadline || Clock::now() >= deadline) {
            return unexpected("JavaScript call or execution time budget exceeded.");
        }

        complete_call(std::move(parsed));
    }

    owner.stop();

    return {};
}

void JavaScriptRuntime::State::Engine::fail_call(const string& error) {
    if (call_completion) {
        complete_call(unexpected(error));
    }
}

void JavaScriptRuntime::State::Engine::complete_call(CallResult result) {
    call_completion->set_value(std::move(result));
    call_completion.reset();
    call_deadline.reset();
}

JavaScriptRuntime::Result JavaScriptRuntime::State::Engine::packet(const Task& task) {
    const auto& event = task.event;
    json metadata{
        {"id", event.original.identifier},
        {"name", task.name ? json(*task.name) : json(nullptr)},
        {"protocolVersion", event.original.context.protocol_version},
        {"state", state_name(event.original.context.state)},
        {"direction", direction_name(event.original.context.direction)},
        {"sessionId", event.session_id},
        {"sequence", std::to_string(event.sequence)},
        {"origin", origin_name(event.origin)},
        {"injected", event.injected},
        {"timestampUnixUs", std::to_string(event.timestamp_unix_us)},
        {"elapsedUs", std::to_string(event.elapsed_us)},
        {"droppedEventsBefore", std::to_string(event.dropped_events_before)},
        {"replayOf", event.replay_of ? json(std::to_string(*event.replay_of)) : json(nullptr)},
        {"draftId", event.draft_id ? json(std::to_string(*event.draft_id)) : json(nullptr)},
        {"decodeError", event.decode_error ? json(*event.decode_error == PacketValidationError::InvalidPacketData ? "invalid_packet_data" : "trailing_packet_data") : json(nullptr)},
        {"delivery", nullptr},
        {"interception", nullptr},
        {"proxyGeneration", owner.proxy_generation ? json(std::to_string(owner.proxy_generation)) : json(nullptr)},
        {"protocolGeneration", event.protocol_generation ? json(std::to_string(*event.protocol_generation)) : json(nullptr)},
        {"decoded", decoded_packet(event)}
    };

    if (event.delivery) {
        metadata["delivery"] = {
            {"sendSequence", std::to_string(event.delivery->send_sequence)},
            {"written", event.delivery->written},
            {"error", event.delivery->error},
            {"heldSequence", event.delivery->held_sequence ? json(std::to_string(*event.delivery->held_sequence)) : json(nullptr)}
        };
    }

    if (event.interception) {
        metadata["interception"] = {
            {"heldSequence", std::to_string(event.interception->held_sequence)},
            {"action", event.interception->action},
            {"bufferedFrames", std::to_string(event.interception->buffered_frames)},
            {"bufferedBytes", std::to_string(event.interception->buffered_bytes)},
            {"hasReplacement", event.interception->replacement.has_value()}
        };
    }

    const auto encoded = metadata.dump();
    deadline = Clock::now() + owner.limits.turn_time;

    const auto argument = [&]() -> JSValue {
        Value object(context, JS_ParseJSON(context, encoded.c_str(), encoded.size(), "packet"));
        if (JS_IsException(object.get())) {
            return JS_EXCEPTION;
        }

        Value payload(context, JS_NewUint8ArrayCopy(context, reinterpret_cast<const std::uint8_t*>(event.original.payload.data()), event.original.payload.size()));
        if (JS_IsException(payload.get()) || JS_SetPropertyStr(context, object.get(), "payload", JS_DupValue(context, payload.get())) < 0) {
            return JS_EXCEPTION;
        }

        return JS_DupValue(context, object.get());
    };

    std::vector<std::uint64_t> listeners;
    for (const auto& [id, callback] : callbacks) {
        listeners.push_back(id);
    }

    Value observed(context, argument());
    if (JS_IsException(observed.get())) {
        return unexpected(exception(context));
    }

    Value epoch(context, JS_NewBigUint64(context, task.loss_epoch));
    if (JS_IsException(epoch.get())) {
        return unexpected(exception(context));
    }

    JSValue parameters[]{observed.get(), epoch.get()};
    Value matched(context, JS_Call(context, packet_handler.get(), JS_UNDEFINED, 2, parameters));
    if (JS_IsException(matched.get())) {
        return unexpected(exception(context));
    }

    for (const auto id : listeners) {
        const auto found = callbacks.find(id);
        if (found == callbacks.end()) {
            continue;
        }

        if (interrupt(runtime, this)) {
            return unexpected("JavaScript execution cancelled or time budget exceeded.");
        }

        Value packet(context, argument());
        Value callback(context, JS_DupValue(context, found->second.get()));
        if (JS_IsException(packet.get())) {
            return unexpected(exception(context));
        }

        auto parameter = packet.get();

        Value result(context, JS_Call(context, callback.get(), JS_UNDEFINED, 1, &parameter));
        if (JS_IsException(result.get())) {
            return unexpected(exception(context));
        }
    }

    return jobs();
}

JavaScriptRuntime::Result JavaScriptRuntime::State::Engine::session(const PlayPacketSessionEvent& event) {
    const auto encoded = json{
        {"sessionId", event.session_id},
        {"protocolVersion", event.context.protocol_version},
        {"protocolGeneration", std::to_string(event.protocol_generation)},
        {"state", state_name(event.context.state)},
        {"proxyGeneration", owner.proxy_generation ? json(std::to_string(owner.proxy_generation)) : json(nullptr)},
        {"closed", event.closed}
    }.dump();

    Value argument(context, JS_ParseJSON(context, encoded.c_str(), encoded.size(), "session"));
    if (JS_IsException(argument.get())) {
        return unexpected(exception(context));
    }

    auto parameter = argument.get();
    Value result(context, JS_Call(context, session_handler.get(), JS_UNDEFINED, 1, &parameter));
    if (JS_IsException(result.get())) {
        return unexpected(exception(context));
    }

    return jobs();
}

JavaScriptRuntime::Result JavaScriptRuntime::State::Engine::loss() {
    Value result(context, JS_Call(context, loss_handler.get(), JS_UNDEFINED, 0, nullptr));
    if (JS_IsException(result.get())) {
        return unexpected(exception(context));
    }

    return jobs();
}

std::optional<std::pair<Clock::time_point, std::uint64_t>> JavaScriptRuntime::State::Engine::next_timer() const {
    std::optional<std::pair<Clock::time_point, std::uint64_t>> result;

    for (const auto& [id, timer] : timers) {
        const auto candidate = std::pair{timer.at, id};
        if (!result || candidate < *result) {
            result = candidate;
        }
    }

    return result;
}

JavaScriptRuntime::Result JavaScriptRuntime::State::Engine::fire(std::uint64_t id) {
    auto found = timers.find(id);
    Value callback = std::move(found->second.callback);
    timers.erase(found);

    Value result(context, JS_Call(context, callback.get(), JS_UNDEFINED, 0, nullptr));
    if (JS_IsException(result.get())) {
        return unexpected(exception(context));
    }

    return jobs();
}

JavaScriptRuntime::Result JavaScriptRuntime::State::Engine::jobs() {
    size_t count = 0;
    while (JS_IsJobPending(runtime)) {
        if (interrupt(runtime, this) || ++count > owner.limits.jobs_per_turn) {
            return unexpected("JavaScript job or execution budget exceeded.");
        }

        JSContext* current = nullptr;
        if (JS_ExecutePendingJob(runtime, &current) < 0) {
            return unexpected(exception(current));
        }
    }

    if (JS_IsPromise(entry_evaluation.get())) {
        const auto state = JS_PromiseState(context, entry_evaluation.get());
        if (state == JS_PROMISE_REJECTED) {
            JS_Throw(context, JS_PromiseResult(context, entry_evaluation.get()));
            return unexpected("Module evaluation failed: " + exception(context));
        }
        if (state == JS_PROMISE_FULFILLED) {
            entry_evaluation = Value{};
        }
    }

    if (call_completion && JS_IsPromise(call_value.get()) && JS_PromiseState(context, call_value.get()) == JS_PROMISE_REJECTED) {
        JS_Throw(context, JS_PromiseResult(context, call_value.get()));
        return unexpected("JavaScript call rejected: " + exception(context));
    }

    if (rejection_overflow) {
        return unexpected("JavaScript rejection limit exceeded.");
    }
    if (!rejections.empty()) {
        JS_Throw(context, JS_DupValue(context, rejections.front().second.get()));
        return unexpected("Unhandled promise rejection: " + exception(context));
    }

    if (interrupt(runtime, this)) {
        return unexpected(owner.cancelled ? "JavaScript execution cancelled." : "JavaScript execution time budget exceeded.");
    }

    return {};
}

string JavaScriptRuntime::State::Engine::text(JSValueConst value) {
    size_t length = 0;
    const auto release = [this](const char* characters) {
        JS_FreeCString(context, characters);
    };
    std::unique_ptr<const char, decltype(release)> characters(JS_ToCStringLen(context, &length, value), release);
    if (!characters) {
        return {};
    }
    return string(characters.get(), std::min(length, owner.limits.message_bytes));
}

string JavaScriptRuntime::State::Engine::exception(JSContext* source) {
    Value failure(source, JS_GetException(source));
    string result;
    if (owner.lifecycle_lost) {
        result = "Session lifecycle observations were lost; JavaScript stopped to prevent stale asynchronous work.";
    } else if (owner.cancelled) {
        result = "JavaScript execution cancelled.";
    } else if (Clock::now() >= deadline) {
        result = "JavaScript execution time budget exceeded.";
    } else {
        result = text(failure.get());
        Value stack(source, JS_GetPropertyStr(source, failure.get(), "stack"));
        if (!JS_IsException(stack.get()) && !JS_IsUndefined(stack.get())) {
            result += "\n" + text(stack.get());
        }
    }

    Value remaining(source, JS_GetException(source));
    return result.empty() ? "JavaScript exception (details unavailable)." : result;
}

int JavaScriptRuntime::State::Engine::interrupt(JSRuntime*, void* opaque) {
    const auto& engine = *static_cast<Engine*>(opaque);
    return engine.owner.cancelled || engine.owner.lifecycle_lost || Clock::now() >= engine.deadline;
}

}
