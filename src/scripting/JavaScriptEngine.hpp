// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "scripting/JavaScriptModules.hpp"
#include "scripting/JavaScriptRuntimeState.hpp"

#include <quickjs.h>

#include <map>
#include <utility>

namespace m1tmc {

namespace javascript {

class Value {
public:
    Value() = default;

    Value(JSContext* context, JSValue value) : context(context), value(value) {
    }

    ~Value() {
        if (context) {
            JS_FreeValue(context, value);
        }
    }

    Value(Value&& other) noexcept : context(other.context), value(other.value) {
        other.context = nullptr;
    }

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

    JSValue get() const {
        return value;
    }

private:
    JSContext* context = nullptr;
    JSValue value = JS_UNDEFINED;
};

}

struct JavaScriptRuntime::State::Engine {
    using Value = javascript::Value;
    using Clock = std::chrono::steady_clock;

    explicit Engine(State& owner);
    ~Engine();

    Result initialize();
    Result load(const Task& task);
    Result evaluate_call(const Task& task);
    Result packet(const Task& task);
    Result session(const PlayPacketSessionEvent& event);
    Result loss();

    Result jobs();
    Result finish_call_if_ready();
    void fail_call(const std::string& error);
    void complete_call(CallResult result);

    std::optional<std::pair<Clock::time_point, std::uint64_t>> next_timer() const;
    Result fire(std::uint64_t id);

    std::string text(JSValueConst value);
    std::string exception(JSContext* source);
    static int interrupt(JSRuntime*, void* opaque);

    static char* normalize_module(JSContext* context, const char* base, const char* name, void* opaque) noexcept;
    static int check_import_attributes(JSContext* context, void*, JSValueConst attributes) noexcept;
    bool set_import_meta(JSValueConst compiled, const std::string& name, bool main);
    static JSModuleDef* load_module(JSContext* context, const char* name, void* opaque, JSValueConst) noexcept;

    static JSValue runtime_stats(JSContext* context, JSValueConst, int, JSValueConst*) noexcept;
    static JSValue on_packet(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept;
    static JSValue remove_callback(JSContext* context, JSValueConst, int, JSValueConst*, int, JSValue* data) noexcept;
    static JSValue schedule(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept;
    static JSValue clear_timer(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept;
    static JSValue loss_epoch(JSContext* context, JSValueConst, int, JSValueConst*) noexcept;
    static JSValue expired(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept;
    static JSValue log(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept;
    static void rejection(JSContext* context, JSValueConst promise, JSValueConst reason, bool handled, void* opaque) noexcept;

    struct FileWork {
        explicit FileWork(Engine& engine) : engine(engine), started(Clock::now()) {
        }

        ~FileWork() {
            engine.deadline += Clock::now() - started;
        }

        Engine& engine;
        Clock::time_point started;
    };

    struct Timer {
        Clock::time_point at;
        Value callback;
    };

    State& owner;
    JavaScriptModules modules;
    Value call_value;
    Value value_encoder;
    std::unique_ptr<std::promise<CallResult>> call_completion;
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

}
