// SPDX-License-Identifier: MPL-2.0

#include "scripting/JavaScriptRuntime.hpp"

#include "JavaScriptAsyncSource.hpp"
#include "protocol/StructuredPacketDecoder.hpp"
#include "scripting/JavaScriptModules.hpp"

#include <nlohmann/json.hpp>
#include <quickjs.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <stdexcept>
#include <utility>

namespace m1tmc {

using nlohmann::json;
using std::lock_guard;
using std::size_t;
using std::string;
using std::unexpected;
using Clock = std::chrono::steady_clock;

namespace {

class Value {
public:
    Value(JSContext* context, JSValue value) : context(context), value(value) {}
    Value() = default;
    ~Value() {
        if (context) {
            JS_FreeValue(context, value);
        }
    }
    Value(Value&& other) noexcept : context(other.context), value(other.value) { other.context = nullptr; }
    Value& operator=(Value&& other) noexcept {
        if (this != &other) {
            if (context) {
                JS_FreeValue(context, value);
            }
            context = other.context;
            value = other.value;
            other.context = nullptr;
        }
        return *this;
    }
    Value(const Value&) = delete;
    Value& operator=(const Value&) = delete;
    JSValue get() const { return value; }

private:
    JSContext* context = nullptr;
    JSValue value = JS_UNDEFINED;
};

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
        result.push_back({{"name", field.name}, {"type", field.type}, {"value", field.value}, {"offset", field.offset}, {"length", field.length},
            {"integer", field.integer ? json(std::to_string(*field.integer)) : json(nullptr)}, {"children", packet_fields(field.children)}});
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
    return {{"status", status}, {"consumed", decoded.consumed}, {"message", decoded.message},
        {"fields", status == "malformed" ? json::array() : packet_fields(decoded.fields)}};
}

}

struct JavaScriptRuntime::State {
    enum class Kind { Load, Call, Packet, Session, Barrier };

    struct Task {
        Kind kind = Kind::Barrier;
        string source;
        string filename;
        bool from_file = false;
        string input;
        std::shared_ptr<std::promise<CallResult>> call_completion;
        PlayPacketEvent event;
        PlayPacketSessionEvent session;
        std::uint64_t loss_epoch = 0;
        std::optional<string> name;
        size_t bytes = 0;
        std::promise<Result> completion;
    };

    State(JavaScriptLimits limits, std::uint64_t proxy_generation, SchedulerClock clock)
        : limits(limits), proxy_generation(proxy_generation), clock(std::move(clock)) {}

    void message(bool error, string text) {
        text.resize(std::min(text.size(), limits.message_bytes));
        lock_guard lock(mutex);
        if (messages.size() == limits.messages) {
            ++status.dropped_messages;
            if (!error) {
                return;
            }
            messages.pop_front();
        }
        messages.push_back({error, std::move(text)});
    }

    void stop() {
        cancelled = true;
        {
            lock_guard lock(mutex);
            status.accepting_events = false;
            for (auto& task : queue) {
                if (task.kind == Kind::Packet) {
                    ++status.dropped_packets;
                } else if (task.kind != Kind::Session) {
                    if (task.call_completion) {
                        task.call_completion->set_value(unexpected("JavaScript call cancelled before execution."));
                    }
                    task.completion.set_value(unexpected("JavaScript runtime stopped before this task executed."));
                }
            }
            queue.clear();
            queued_bytes = 0;
        }
        ready.notify_all();
    }

    bool publish(const PlayPacketEvent& event) {
        lock_guard lock(mutex);
        size_t bytes = sizeof(Task);
        const auto account = [&](size_t length) {
            if (length > limits.queued_bytes - std::min(bytes, limits.queued_bytes)) {
                return false;
            }
            bytes += length;
            return true;
        };
        if (!status.accepting_events || cancelled || event.original.payload.size() > limits.packet_bytes || queue.size() >= limits.queued_tasks ||
            !account(event.session_id.size()) || !account(event.original.payload.size()) || !account(event.original.name ? event.original.name->size() : 0) ||
            (event.delivery && !account(event.delivery->error.size())) ||
            (event.interception &&
                (!account(event.interception->action.size()) ||
                    (event.interception->replacement && !account(event.interception->replacement->payload.size())))) ||
            bytes > limits.queued_bytes - queued_bytes) {
            ++status.dropped_packets;
            if (status.accepting_events && !cancelled) {
                notify_loss(false);
            }
            return false;
        }
        if (event.dropped_events_before) {
            notify_loss(false);
        }
        try {
            Task task;
            task.kind = Kind::Packet;
            task.event = event;
            task.event.entities.reset();
            task.loss_epoch = loss_epoch.load();
            if (event.original.name) {
                task.name = string(*event.original.name);
            }
            task.event.original.name.reset();
            task.bytes = bytes;
            queue.push_back(std::move(task));
        } catch (const std::exception&) {
            ++status.dropped_packets;
            notify_loss(false);
            return false;
        }
        queued_bytes += bytes;
        ready.notify_one();
        return true;
    }

    void notify_loss(bool lifecycle) {
        if (cancelled) {
            return;
        }
        ++loss_epoch;
        if (lifecycle) {
            lifecycle_lost = true;
        }
        ready.notify_one();
    }

    bool publish_session(const PlayPacketSessionEvent& event) {
        lock_guard lock(mutex);
        if (!status.accepting_events || cancelled) {
            return false;
        }
        const auto bytes = sizeof(Task) + event.session_id.size();
        if (queue.size() >= limits.queued_tasks || bytes > limits.queued_bytes - queued_bytes) {
            notify_loss(true);
            return false;
        }
        try {
            Task task;
            task.kind = Kind::Session;
            task.session = event;
            task.bytes = bytes;
            queue.push_back(std::move(task));
        } catch (...) {
            notify_loss(true);
            return false;
        }
        queued_bytes += bytes;
        ready.notify_one();
        return true;
    }

    std::future<Result> submit(Task task) {
        if (!task.bytes) {
            task.bytes = sizeof(Task);
        }
        auto future = task.completion.get_future();
        lock_guard lock(mutex);
        string error;
        if (!started || cancelled) {
            error = "JavaScript runtime is not running.";
        } else if ((task.kind == Kind::Load || task.kind == Kind::Call) && load_requested) {
            error = "A runtime accepts one script. Create a new runtime to replace it.";
        } else if ((task.kind == Kind::Load || task.kind == Kind::Call) &&
            (task.source.size() > limits.source_bytes || task.filename.size() > 1024 || task.filename.find('\0') != string::npos)) {
            error = "JavaScript source or filename exceeds the input limits.";
        } else if (queue.size() >= limits.queued_tasks || task.bytes > limits.queued_bytes - queued_bytes) {
            error = "JavaScript task queue is full.";
        }
        if (!error.empty()) {
            if (task.call_completion) {
                task.call_completion->set_value(unexpected(error));
            }
            task.completion.set_value(unexpected(error));
            return future;
        }
        const bool loads_script = task.kind == Kind::Load || task.kind == Kind::Call;
        const auto submitted_bytes = task.bytes;
        queue.push_back(std::move(task));
        queued_bytes += submitted_bytes;
        if (loads_script) {
            load_requested = true;
        }
        ready.notify_one();
        return future;
    }

    struct Engine {
        explicit Engine(State& owner) : owner(owner), modules(owner.limits.module_files, owner.limits.module_bytes, owner.limits.source_bytes) {}
        ~Engine() {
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

        struct FileWork {
            explicit FileWork(Engine& engine) : engine(engine), started(Clock::now()) {}
            ~FileWork() { engine.deadline += Clock::now() - started; }
            Engine& engine;
            Clock::time_point started;
        };

        static char* normalize_module(JSContext* context, const char* base, const char* name, void* opaque) noexcept {
            auto& engine = *static_cast<Engine*>(opaque);
            try {
                FileWork work(engine);
                size_t length = 0;
                while (length <= 1024 && name[length]) {
                    ++length;
                }
                if (length > 1024) {
                    JS_ThrowReferenceError(context, "Module specifier exceeds 1024 bytes");
                    return nullptr;
                }
                const auto resolved = engine.modules.resolve(base, string(name, length));
                if (!resolved) {
                    JS_ThrowReferenceError(context, "Cannot import '%s' from '%s': %s", name, base, resolved.error().c_str());
                    return nullptr;
                }
                return js_strdup(context, resolved->c_str());
            } catch (const std::exception& error) {
                JS_ThrowInternalError(context, "Module resolution failed: %s", error.what());
                return nullptr;
            } catch (...) {
                JS_ThrowOutOfMemory(context);
                return nullptr;
            }
        }

        static int check_import_attributes(JSContext* context, void*, JSValueConst attributes) noexcept {
            if (JS_IsUndefined(attributes)) {
                return 0;
            }
            JSPropertyEnum* properties = nullptr;
            std::uint32_t count = 0;
            if (JS_GetOwnPropertyNames(context, &properties, &count, attributes, JS_GPN_STRING_MASK) < 0) {
                return -1;
            }
            JS_FreePropertyEnum(context, properties, count);
            if (count) {
                JS_ThrowTypeError(context, "Only JavaScript imports without import attributes are supported");
                return -1;
            }
            return 0;
        }

        bool set_import_meta(JSValueConst compiled, const string& name, bool main) {
            auto* module = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(compiled));
            Value meta(context, JS_GetImportMeta(context, module));
            const auto url = JavaScriptModules::file_url(name);
            Value value(context, JS_NewStringLen(context, url.data(), url.size()));
            return !JS_IsException(meta.get()) && !JS_IsException(value.get()) &&
                JS_SetPropertyStr(context, meta.get(), "url", JS_DupValue(context, value.get())) >= 0 &&
                JS_SetPropertyStr(context, meta.get(), "main", JS_NewBool(context, main)) >= 0;
        }

        static JSModuleDef* load_module(JSContext* context, const char* name, void* opaque, JSValueConst) noexcept {
            auto& engine = *static_cast<Engine*>(opaque);
            try {
                std::expected<const string*, string> source;
                {
                    FileWork work(engine);
                    source = engine.modules.read(name);
                }
                if (!source) {
                    JS_ThrowReferenceError(context, "Cannot load module '%s': %s", name, source.error().c_str());
                    return nullptr;
                }
                Value compiled(context, JS_Eval(context, (*source)->c_str(), (*source)->size(), name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY));
                if (JS_IsException(compiled.get()) || !engine.set_import_meta(compiled.get(), name, false)) {
                    return nullptr;
                }
                return static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(compiled.get()));
            } catch (const std::exception& error) {
                JS_ThrowInternalError(context, "Module '%s' failed: %s", name, error.what());
                return nullptr;
            } catch (...) {
                JS_ThrowOutOfMemory(context);
                return nullptr;
            }
        }

        static JSValue runtime_stats(JSContext* context, JSValueConst, int, JSValueConst*) noexcept {
            const auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
            try {
                JSMemoryUsage memory{};
                JS_ComputeMemoryUsage(engine.runtime, &memory);
                const auto& limits = engine.owner.limits;
                const auto encoded = json{{"pendingTimers", engine.timers.size()}, {"packetSubscriptions", engine.callbacks.size()},
                    {"loadedSourceFiles", engine.modules.file_count()}, {"loadedSourceBytes", engine.modules.byte_count()},
                    {"memoryUsedBytes", memory.memory_used_size}, {"memoryLimitBytes", limits.memory_bytes},
                    {"eventLossGeneration", std::to_string(engine.owner.loss_epoch.load())},
                    {"limits",
                        {{"timers", limits.timers}, {"packetWaits", limits.packet_waits}, {"sessions", limits.sessions}, {"sourceFiles", limits.module_files},
                            {"sourceBytes", limits.module_bytes}, {"sourceBytesPerFile", limits.source_bytes}}}}
                                         .dump();
                return JS_ParseJSON(context, encoded.c_str(), encoded.size(), "runtime statistics");
            } catch (...) {
                return JS_ThrowOutOfMemory(context);
            }
        }

        static int interrupt(JSRuntime*, void* opaque) {
            const auto& engine = *static_cast<Engine*>(opaque);
            return engine.owner.cancelled || engine.owner.lifecycle_lost || Clock::now() >= engine.deadline;
        }

        string text(JSValueConst value) {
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

        string exception(JSContext* source) {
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

        static JSValue on_packet(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
            auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
            if (count != 1 || !JS_IsFunction(context, arguments[0])) {
                return JS_ThrowTypeError(context, "onPacket requires one function");
            }
            if (engine.callbacks.size() >= engine.owner.limits.callbacks) {
                return JS_ThrowRangeError(context, "Packet callback limit reached");
            }
            try {
                const auto id = engine.next_handle++;
                if (id > 9007199254740991ULL) {
                    return JS_ThrowRangeError(context, "JavaScript handle limit reached");
                }
                auto handle = JS_NewInt64(context, static_cast<std::int64_t>(id));
                Value remove(context, JS_NewCFunctionData(context, remove_callback, 0, 0, 1, &handle));
                if (JS_IsException(remove.get())) {
                    return JS_EXCEPTION;
                }
                engine.callbacks.emplace(id, Value(context, JS_DupValue(context, arguments[0])));
                return JS_DupValue(context, remove.get());
            } catch (...) {
                return JS_ThrowOutOfMemory(context);
            }
        }

        static JSValue remove_callback(JSContext* context, JSValueConst, int, JSValueConst*, int, JSValue* data) noexcept {
            auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
            std::int64_t id = 0;
            if (JS_ToInt64(context, &id, data[0]) < 0) {
                return JS_EXCEPTION;
            }
            engine.callbacks.erase(static_cast<std::uint64_t>(id));
            return JS_UNDEFINED;
        }

        static JSValue schedule(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
            auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
            double duration = 0;
            if (count != 2 || !JS_IsFunction(context, arguments[0]) || !JS_IsNumber(arguments[1]) || JS_ToFloat64(context, &duration, arguments[1]) < 0 ||
                !std::isfinite(duration) || duration < 0 || duration > 86400000 || std::floor(duration) != duration) {
                return JS_ThrowTypeError(context, "Timer requires a function and an integer delay from 0 to 86400000 milliseconds");
            }
            if (engine.timers.size() >= engine.owner.limits.timers || engine.next_handle > 9007199254740991ULL) {
                return JS_ThrowRangeError(context, "JavaScript timer or handle limit reached");
            }
            try {
                const auto id = engine.next_handle++;
                engine.timers.emplace(id,
                    Timer{engine.owner.clock() + std::chrono::milliseconds(static_cast<std::int64_t>(duration)),
                        Value(context, JS_DupValue(context, arguments[0]))});
                return JS_NewInt64(context, static_cast<std::int64_t>(id));
            } catch (...) {
                return JS_ThrowOutOfMemory(context);
            }
        }

        static JSValue clear_timer(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
            auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
            if (!count || !JS_IsNumber(arguments[0])) {
                return JS_UNDEFINED;
            }
            std::int64_t id = 0;
            if (JS_ToInt64(context, &id, arguments[0]) < 0) {
                return JS_EXCEPTION;
            }
            engine.timers.erase(static_cast<std::uint64_t>(id));
            return JS_UNDEFINED;
        }

        static JSValue loss_epoch(JSContext* context, JSValueConst, int, JSValueConst*) noexcept {
            const auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
            return JS_NewBigUint64(context, engine.owner.loss_epoch.load());
        }

        static JSValue expired(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
            auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
            std::int64_t id = 0;
            if (count != 1 || JS_ToInt64(context, &id, arguments[0]) < 0) {
                return JS_EXCEPTION;
            }
            const auto timer = engine.timers.find(static_cast<std::uint64_t>(id));
            try {
                return JS_NewBool(context, timer == engine.timers.end() || timer->second.at <= engine.owner.clock());
            } catch (const std::bad_alloc&) {
                return JS_ThrowOutOfMemory(context);
            } catch (const std::exception& error) {
                return JS_ThrowInternalError(context, "Timer clock failed: %s", error.what());
            } catch (...) {
                return JS_ThrowInternalError(context, "Timer clock failed");
            }
        }

        static JSValue log(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
            auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
            try {
                const auto message = count ? engine.text(arguments[0]) : string{};
                if (JS_HasException(context)) {
                    return JS_EXCEPTION;
                }
                engine.owner.message(false, message);
                return JS_UNDEFINED;
            } catch (...) {
                return JS_ThrowOutOfMemory(context);
            }
        }

        static void rejection(JSContext* context, JSValueConst promise, JSValueConst reason, bool handled, void* opaque) noexcept {
            auto& engine = *static_cast<Engine*>(opaque);
            for (auto entry = engine.rejections.begin(); entry != engine.rejections.end(); ++entry) {
                if (JS_IsStrictEqual(context, entry->first.get(), promise)) {
                    if (handled) {
                        engine.rejections.erase(entry);
                    }
                    return;
                }
            }
            if (!handled) {
                try {
                    if (engine.rejections.size() >= engine.owner.limits.jobs_per_turn) {
                        engine.rejection_overflow = true;
                        return;
                    }
                    engine.rejections.emplace_back(Value(context, JS_DupValue(context, promise)), Value(context, JS_DupValue(context, reason)));
                } catch (...) {
                    engine.rejection_overflow = true;
                }
            }
        }

        Result initialize() {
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
            if (JS_IsException(api.get()) || JS_IsException(packet_function.get()) || JS_IsException(log_function.get()) ||
                JS_SetPropertyStr(context, api.get(), "onPacket", JS_DupValue(context, packet_function.get())) < 0 ||
                JS_SetPropertyStr(context, api.get(), "log", JS_DupValue(context, log_function.get())) < 0 ||
                JS_SetPropertyStr(context, global.get(), "m1tmc", JS_DupValue(context, api.get())) < 0) {
                return unexpected(exception(context));
            }
            Value native(context, JS_NewObject(context));
            if (JS_IsException(native.get())) {
                return unexpected(exception(context));
            }
            for (const auto& function : std::vector<std::pair<const char*, JSCFunction*>>{{"onPacket", on_packet}, {"schedule", schedule},
                     {"clear", clear_timer}, {"lossEpoch", loss_epoch}, {"expired", expired}, {"runtimeStats", runtime_stats}}) {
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

        Result jobs() {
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

        Result load(const Task& task) {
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

        void fail_call(const string& error) {
            if (call_completion) {
                call_completion->set_value(unexpected(error));
                call_completion.reset();
                call_deadline.reset();
            }
        }

        Result finish_call() {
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
                call_completion->set_value(std::move(parsed));
                call_completion.reset();
                call_deadline.reset();
            }
            owner.stop();
            return {};
        }

        Result invoke(const Task& task) {
            call_deadline = owner.clock() + owner.limits.call_timeout;
            const string encoder = R"JS((() => {
                const stringify = JSON.stringify;
                const ownKeys = Reflect.ownKeys;
                const descriptorOf = Object.getOwnPropertyDescriptor;
                const prototypeOf = Object.getPrototypeOf;
                const objectPrototype = Object.prototype;
                const isArray = Array.isArray;
                const finite = Number.isFinite;
                const integer = Number.isInteger;
                const safeInteger = Number.isSafeInteger;
                const TypeFailure = TypeError;
                const RangeFailure = RangeError;
                return value => {
                    let count = 0;
                    const ancestors = [];
                    function encode(value, depth) {
                        if (++count > 4096 || depth > 32) {
                            throw new RangeFailure('Value nesting or item limit exceeded');
                        }
                        if (value === null || typeof value === 'string' || typeof value === 'boolean') {
                            return stringify(value);
                        }
                        if (typeof value === 'number' && finite(value) && (!integer(value) || safeInteger(value))) {
                            return stringify(value);
                        }
                        if (typeof value !== 'object') {
                            throw new TypeFailure('Values must be finite JSON-compatible data');
                        }
                        for (let index = 0; index < ancestors.length; ++index) {
                            if (ancestors[index] === value) {
                                throw new TypeFailure('Cyclic values cannot cross the call boundary');
                            }
                        }
                        const array = isArray(value);
                        if (!array && prototypeOf(value) !== objectPrototype && prototypeOf(value) !== null) {
                            throw new TypeFailure('Only arrays and plain objects can cross the call boundary');
                        }
                        ancestors[ancestors.length] = value;
                        const keys = ownKeys(value);
                        let items = 0;
                        let encoded = array ? '[' : '{';
                        for (let index = 0; index < keys.length; ++index) {
                            const key = keys[index];
                            if (array && key === 'length') {
                                continue;
                            }
                            const descriptor = descriptorOf(value, key);
                            if (typeof key !== 'string' || !descriptor.enumerable || descriptor.get || descriptor.set
                                || (array && key !== '' + items)) {
                                throw new TypeFailure('Values need ordinary data properties and dense arrays');
                            }
                            if (items++) {
                                encoded += ',';
                            }
                            encoded += (array ? '' : stringify(key) + ':') + encode(descriptor.value, depth + 1);
                        }
                        if (array && items !== value.length) {
                            throw new TypeFailure('Sparse arrays are unsupported');
                        }
                        ancestors.length -= 1;
                        return encoded + (array ? ']' : '}');
                    }
                    return encode(value, 0);
                };
            })())JS";
            value_encoder = Value(context, JS_Eval(context, encoder.c_str(), encoder.size(), "value-transfer.js", JS_EVAL_TYPE_GLOBAL));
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

        Result packet(const Task& task) {
            const auto& event = task.event;
            json metadata{{"id", event.original.identifier}, {"name", task.name ? json(*task.name) : json(nullptr)},
                {"protocolVersion", event.original.context.protocol_version}, {"state", state_name(event.original.context.state)},
                {"direction", direction_name(event.original.context.direction)}, {"sessionId", event.session_id}, {"sequence", std::to_string(event.sequence)},
                {"origin", origin_name(event.origin)}, {"injected", event.injected}, {"timestampUnixUs", std::to_string(event.timestamp_unix_us)},
                {"elapsedUs", std::to_string(event.elapsed_us)}, {"droppedEventsBefore", std::to_string(event.dropped_events_before)},
                {"replayOf", event.replay_of ? json(std::to_string(*event.replay_of)) : json(nullptr)},
                {"draftId", event.draft_id ? json(std::to_string(*event.draft_id)) : json(nullptr)},
                {"decodeError",
                    event.decode_error ? json(*event.decode_error == PacketValidationError::InvalidPacketData ? "invalid_packet_data" : "trailing_packet_data")
                                       : json(nullptr)},
                {"delivery", nullptr}, {"interception", nullptr},
                {"proxyGeneration", owner.proxy_generation ? json(std::to_string(owner.proxy_generation)) : json(nullptr)},
                {"protocolGeneration", event.protocol_generation ? json(std::to_string(*event.protocol_generation)) : json(nullptr)},
                {"decoded", decoded_packet(event)}};
            if (event.delivery) {
                metadata["delivery"] = {{"sendSequence", std::to_string(event.delivery->send_sequence)}, {"written", event.delivery->written},
                    {"error", event.delivery->error},
                    {"heldSequence", event.delivery->held_sequence ? json(std::to_string(*event.delivery->held_sequence)) : json(nullptr)}};
            }
            if (event.interception) {
                metadata["interception"] = {{"heldSequence", std::to_string(event.interception->held_sequence)}, {"action", event.interception->action},
                    {"bufferedFrames", std::to_string(event.interception->buffered_frames)},
                    {"bufferedBytes", std::to_string(event.interception->buffered_bytes)}, {"hasReplacement", event.interception->replacement.has_value()}};
            }
            const auto encoded = metadata.dump();
            deadline = Clock::now() + owner.limits.turn_time;
            const auto argument = [&]() -> JSValue {
                Value object(context, JS_ParseJSON(context, encoded.c_str(), encoded.size(), "packet"));
                if (JS_IsException(object.get())) {
                    return JS_EXCEPTION;
                }
                Value payload(context,
                    JS_NewUint8ArrayCopy(context, reinterpret_cast<const std::uint8_t*>(event.original.payload.data()), event.original.payload.size()));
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

        Result session(const PlayPacketSessionEvent& event) {
            const auto encoded = json{{"sessionId", event.session_id}, {"protocolVersion", event.context.protocol_version},
                {"protocolGeneration", std::to_string(event.protocol_generation)}, {"state", state_name(event.context.state)},
                {"proxyGeneration", owner.proxy_generation ? json(std::to_string(owner.proxy_generation)) : json(nullptr)},
                {"closed",
                    event.closed}}.dump();
            Value argument(context, JS_ParseJSON(context, encoded.c_str(), encoded.size(), "session"));
            auto parameter = argument.get();
            Value result(context, JS_IsException(parameter) ? JS_EXCEPTION : JS_Call(context, session_handler.get(), JS_UNDEFINED, 1, &parameter));
            return JS_IsException(result.get()) ? Result(unexpected(exception(context))) : jobs();
        }

        Result loss() {
            Value result(context, JS_Call(context, loss_handler.get(), JS_UNDEFINED, 0, nullptr));
            return JS_IsException(result.get()) ? Result(unexpected(exception(context))) : jobs();
        }

        struct Timer {
            Clock::time_point at;
            Value callback;
        };

        std::optional<std::pair<Clock::time_point, std::uint64_t>> next_timer() const {
            std::optional<std::pair<Clock::time_point, std::uint64_t>> result;
            for (const auto& [id, timer] : timers) {
                const auto candidate = std::pair{timer.at, id};
                if (!result || candidate < *result) {
                    result = candidate;
                }
            }
            return result;
        }

        Result fire(std::uint64_t id) {
            auto found = timers.find(id);
            Value callback = std::move(found->second.callback);
            timers.erase(found);
            Value result(context, JS_Call(context, callback.get(), JS_UNDEFINED, 0, nullptr));
            return JS_IsException(result.get()) ? Result(unexpected(exception(context))) : jobs();
        }

        State& owner;
        JavaScriptModules modules;
        Value call_value;
        Value value_encoder;
        std::shared_ptr<std::promise<CallResult>> call_completion;
        std::optional<Clock::time_point> call_deadline;
        Value entry_evaluation;
        JSRuntime* runtime = nullptr;
        JSContext* context = nullptr;
        std::map<std::uint64_t, Value> callbacks;
        std::map<std::uint64_t, Timer> timers;
        std::uint64_t next_handle = 1;
        Value packet_handler;
        Value session_handler;
        Value loss_handler;
        std::vector<std::pair<Value, Value>> rejections;
        bool rejection_overflow = false;
        Clock::time_point deadline = Clock::now() + std::chrono::seconds(1);
    };

    void run(std::promise<Result> startup) {
        bool announced = false;
        try {
            Engine engine(*this);
            const auto initialized = engine.initialize();
            startup.set_value(initialized);
            announced = true;
            if (!initialized) {
                message(true, initialized.error());
                stop();
            }
            std::uint64_t observed_loss = 0;
            bool last_timer = false;
            while (!cancelled) {
                std::optional<Task> task;
                std::optional<std::uint64_t> timer;
                bool lost = false;
                bool call_expired = false;
                {
                    std::unique_lock lock(mutex);
                    while (!cancelled) {
                        const auto next = engine.next_timer();
                        call_expired = engine.call_deadline && clock() >= *engine.call_deadline;
                        if (call_expired) {
                            break;
                        }
                        lost = observed_loss != loss_epoch.load() || lifecycle_lost;
                        if (lost) {
                            observed_loss = loss_epoch.load();
                            break;
                        }
                        const auto session = std::find_if(queue.begin(), queue.end(), [](const Task& queued) { return queued.kind == Kind::Session; });
                        if (session != queue.end()) {
                            task = std::move(*session);
                            queue.erase(session);
                            queued_bytes -= task->bytes;
                            break;
                        }
                        if (next && next->first <= clock() && (queue.empty() || !last_timer)) {
                            timer = next->second;
                            break;
                        }
                        if (!queue.empty()) {
                            task = std::move(queue.front());
                            queue.pop_front();
                            queued_bytes -= task->bytes;
                            break;
                        }
                        if (next || engine.call_deadline) {
                            auto wake = engine.call_deadline.value_or(Clock::time_point::max());
                            if (next) {
                                wake = std::min(wake, next->first);
                            }
                            ready.wait_for(lock, wake - clock());
                        } else {
                            ready.wait(lock);
                        }
                    }
                    if (cancelled) {
                        if (task && task->kind != Kind::Packet && task->kind != Kind::Session) {
                            if (task->call_completion) {
                                task->call_completion->set_value(unexpected("JavaScript call cancelled before execution."));
                            }
                            task->completion.set_value(unexpected("JavaScript runtime stopped before this task executed."));
                        }
                        break;
                    }
                    status.executing = true;
                }
                if (task && task->kind == Kind::Call) {
                    engine.call_completion = task->call_completion;
                }
                engine.deadline = Clock::now() + limits.turn_time;
                Result result;
                try {
                    if (call_expired) {
                        result = unexpected("JavaScript call timeout exceeded.");
                    } else if (lifecycle_lost) {
                        result = unexpected("Session lifecycle observations were lost; JavaScript stopped to prevent stale asynchronous work.");
                    } else if (cancelled) {
                        result = unexpected("JavaScript execution cancelled.");
                    } else if (lost) {
                        result = engine.loss();
                    } else if (timer) {
                        result = engine.fire(*timer);
                    } else if (task->kind == Kind::Call) {
                        result = engine.invoke(*task);
                    } else if (task->kind == Kind::Load) {
                        result = engine.load(*task);
                    } else if (task->kind == Kind::Packet) {
                        result = engine.packet(*task);
                    } else if (task->kind == Kind::Session) {
                        result = engine.session(task->session);
                    }
                    if (result) {
                        result = engine.finish_call();
                    }
                } catch (const std::exception& failure) {
                    result = unexpected("JavaScript host failure: " + string(failure.what()));
                }
                last_timer = timer.has_value();
                if (!result) {
                    engine.fail_call(result.error());
                    message(true, result.error());
                    stop();
                }
                {
                    lock_guard lock(mutex);
                    status.executing = false;
                    status.pending_timers = engine.timers.size();
                    status.loaded_source_files = engine.modules.file_count();
                    status.loaded_source_bytes = engine.modules.byte_count();
                    if (result && task && (task->kind == Kind::Load || task->kind == Kind::Call) && !cancelled) {
                        status.accepting_events = true;
                    }
                    if (result && task && task->kind == Kind::Packet) {
                        ++status.processed_packets;
                    }
                }
                if (task && task->kind != Kind::Packet && task->kind != Kind::Session) {
                    task->completion.set_value(result);
                }
            }
        } catch (const std::exception& failure) {
            if (!announced) {
                startup.set_value(unexpected(failure.what()));
            } else {
                message(true, "JavaScript host failure: " + string(failure.what()));
            }
            stop();
        }
        lock_guard lock(mutex);
        status.executing = false;
        status.stopped = true;
        status.pending_timers = 0;
    }

    JavaScriptLimits limits;
    std::uint64_t proxy_generation;
    SchedulerClock clock;
    std::atomic<std::uint64_t> loss_epoch{0};
    std::atomic<bool> lifecycle_lost{false};
    std::atomic<bool> cancelled{false};
    bool started = false;
    bool load_requested = false;
    mutable std::mutex mutex;
    std::condition_variable ready;
    std::deque<Task> queue;
    size_t queued_bytes = 0;
    std::deque<JavaScriptMessage> messages;
    JavaScriptSnapshot status;
};

JavaScriptRuntime::JavaScriptRuntime(JavaScriptLimits limits, std::uint64_t proxy_generation, SchedulerClock clock)
    : state(std::make_shared<State>(limits, proxy_generation, clock ? std::move(clock) : SchedulerClock(Clock::now))) {
    if (!limits.memory_bytes || !limits.stack_bytes || !limits.source_bytes || !limits.packet_bytes || !limits.queued_tasks || !limits.queued_bytes ||
        !limits.callbacks || !limits.jobs_per_turn || !limits.messages || !limits.message_bytes || !limits.timers || !limits.packet_waits || !limits.sessions ||
        !limits.module_files || !limits.module_bytes || !limits.value_bytes || limits.call_timeout.count() <= 0 ||
        limits.call_timeout > std::chrono::minutes(1) || limits.stack_bytes > 256 * 1024 || limits.turn_time.count() <= 0 ||
        limits.turn_time > std::chrono::minutes(1)) {
        throw std::invalid_argument("JavaScript resource budgets must be positive and finite.");
    }
}

JavaScriptRuntime::~JavaScriptRuntime() {
    close();
}

JavaScriptRuntime::Result JavaScriptRuntime::start() {
    lock_guard lifecycle_lock(lifecycle_mutex);
    {
        lock_guard lock(state->mutex);
        if (state->started || state->cancelled) {
            return unexpected("JavaScript runtime cannot be restarted.");
        }
        state->started = true;
    }
    std::promise<Result> startup;
    auto initialized = startup.get_future();
    try {
        worker = std::thread([owner = state, startup = std::move(startup)]() mutable { owner->run(std::move(startup)); });
    } catch (const std::exception& error) {
        state->stop();
        return unexpected(error.what());
    }
    return initialized.get();
}

std::future<JavaScriptRuntime::Result> JavaScriptRuntime::load(string source, string filename) {
    State::Task task;
    task.kind = State::Kind::Load;
    task.bytes = sizeof(State::Task) + source.size() + filename.size();
    task.source = std::move(source);
    task.filename = std::move(filename);
    return state->submit(std::move(task));
}

std::future<JavaScriptRuntime::Result> JavaScriptRuntime::load_file(std::filesystem::path path) {
    State::Task task;
    task.kind = State::Kind::Load;
    task.from_file = true;
    task.filename = path.generic_string();
    task.bytes = sizeof(State::Task) + task.filename.size();
    return state->submit(std::move(task));
}

std::future<JavaScriptRuntime::CallResult> JavaScriptRuntime::invoke(string function, json input, string filename) {
    auto completion = std::make_shared<std::promise<CallResult>>();
    auto future = completion->get_future();
    try {
        std::size_t count = 0;
        std::size_t text_bytes = 0;
        const auto account = [&](std::size_t bytes) {
            if (bytes > state->limits.value_bytes - text_bytes) {
                return false;
            }
            text_bytes += bytes;
            return true;
        };
        const auto validate = [&](const auto& visit, const json& value, unsigned depth) -> bool {
            if (++count > 4096 || depth > 32 || value.is_binary() || value.is_discarded()) {
                return false;
            }
            if (value.is_string() && !account(value.get_ref<const string&>().size())) {
                return false;
            }
            if (value.is_object()) {
                for (const auto& item : value.items()) {
                    if (!account(item.key().size())) {
                        return false;
                    }
                }
            }
            if (value.is_number()) {
                const auto number = value.get<double>();
                if (!std::isfinite(number) || (std::trunc(number) == number && std::abs(number) > 9007199254740991.0)) {
                    return false;
                }
            }
            if (value.is_structured()) {
                for (const auto& child : value) {
                    if (!visit(visit, child, depth + 1)) {
                        return false;
                    }
                }
            }
            return true;
        };
        if (!validate(validate, input, 0)) {
            completion->set_value(unexpected("Call input must be finite JSON data with safe integers, at most 32 levels and 4096 values."));
            return future;
        }
        State::Task task;
        task.kind = State::Kind::Call;
        task.source = std::move(function);
        task.filename = std::move(filename);
        task.input = input.dump();
        if (task.input.size() > state->limits.value_bytes) {
            completion->set_value(unexpected("Call input exceeds the value byte limit."));
            return future;
        }
        task.call_completion = completion;
        task.bytes = sizeof(State::Task) + task.source.size() + task.input.size() + task.filename.size();
        state->submit(std::move(task));
    } catch (const std::exception& error) {
        completion->set_value(unexpected("Could not submit JavaScript call: " + string(error.what())));
    }
    return future;
}

bool JavaScriptRuntime::publish(const PlayPacketEvent& event) {
    return state->publish(event);
}

JavaScriptRuntime::PacketSink JavaScriptRuntime::packet_sink() const {
    return [owner = std::weak_ptr<State>(state)](const PlayPacketEvent& event) {
        const auto locked = owner.lock();
        return locked && locked->publish(event);
    };
}

JavaScriptRuntime::SessionSink JavaScriptRuntime::session_sink() const {
    return [owner = std::weak_ptr<State>(state)](const PlayPacketSessionEvent& event) {
        const auto locked = owner.lock();
        return locked && locked->publish_session(event);
    };
}

JavaScriptRuntime::LossSink JavaScriptRuntime::loss_sink() const {
    return [owner = std::weak_ptr<State>(state)](bool lifecycle) {
        if (const auto locked = owner.lock()) {
            locked->notify_loss(lifecycle);
        }
    };
}

std::future<JavaScriptRuntime::Result> JavaScriptRuntime::synchronize() {
    return state->submit(State::Task{});
}

void JavaScriptRuntime::cancel() {
    state->stop();
}

void JavaScriptRuntime::close() {
    state->stop();
    lock_guard lock(lifecycle_mutex);
    if (worker.joinable()) {
        worker.join();
    } else {
        lock_guard state_lock(state->mutex);
        state->status.stopped = true;
    }
}

std::vector<JavaScriptMessage> JavaScriptRuntime::take_messages() {
    lock_guard lock(state->mutex);
    std::vector<JavaScriptMessage> result;
    result.reserve(state->messages.size());
    while (!state->messages.empty()) {
        result.push_back(std::move(state->messages.front()));
        state->messages.pop_front();
    }
    return result;
}

JavaScriptSnapshot JavaScriptRuntime::snapshot() const {
    lock_guard lock(state->mutex);
    auto result = state->status;
    result.queued_tasks = state->queue.size();
    return result;
}

}
