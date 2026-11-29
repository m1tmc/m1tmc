// SPDX-License-Identifier: MPL-2.0

#include "scripting/JavaScriptEngine.hpp"

#include <cmath>
#include <stdexcept>

namespace m1tmc {

using nlohmann::json;
using std::string;

JSValue JavaScriptRuntime::State::Engine::runtime_stats(JSContext* context, JSValueConst, int, JSValueConst*) noexcept {
    const auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));

    try {
        JSMemoryUsage memory{};
        JS_ComputeMemoryUsage(engine.runtime, &memory);

        const auto& limits = engine.owner.limits;
        const json statistics{
            {"pendingTimers", engine.timers.size()},
            {"packetSubscriptions", engine.callbacks.size()},
            {"loadedSourceFiles", engine.modules.file_count()},
            {"loadedSourceBytes", engine.modules.byte_count()},
            {"memoryUsedBytes", memory.memory_used_size},
            {"memoryLimitBytes", limits.memory_bytes},
            {"eventLossGeneration", std::to_string(engine.owner.loss_epoch.load())},
            {"limits", {
                {"timers", limits.timers},
                {"packetWaits", limits.packet_waits},
                {"sessions", limits.sessions},
                {"sourceFiles", limits.module_files},
                {"sourceBytes", limits.module_bytes},
                {"sourceBytesPerFile", limits.source_bytes}
            }}
        };
        const auto encoded = statistics.dump();

        return JS_ParseJSON(context, encoded.c_str(), encoded.size(), "runtime statistics");
    } catch (...) {
        return JS_ThrowOutOfMemory(context);
    }
}

JSValue JavaScriptRuntime::State::Engine::on_packet(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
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

JSValue JavaScriptRuntime::State::Engine::remove_callback(JSContext* context, JSValueConst, int, JSValueConst*, int, JSValue* data) noexcept {
    auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));

    std::int64_t id = 0;
    if (JS_ToInt64(context, &id, data[0]) < 0) {
        return JS_EXCEPTION;
    }

    engine.callbacks.erase(static_cast<std::uint64_t>(id));
    return JS_UNDEFINED;
}

JSValue JavaScriptRuntime::State::Engine::schedule(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
    auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
    double duration = 0;

    if (
        count != 2 ||
        !JS_IsFunction(context, arguments[0]) ||
        !JS_IsNumber(arguments[1]) ||
        JS_ToFloat64(context, &duration, arguments[1]) < 0 ||
        !std::isfinite(duration) ||
        duration < 0 ||
        duration > 86400000 ||
        std::floor(duration) != duration
    ) {
        return JS_ThrowTypeError(context, "Timer requires a function and an integer delay from 0 to 86400000 milliseconds");
    }

    if (engine.timers.size() >= engine.owner.limits.timers || engine.next_handle > 9007199254740991ULL) {
        return JS_ThrowRangeError(context, "JavaScript timer or handle limit reached");
    }

    try {
        const auto id = engine.next_handle++;
        const auto at = engine.owner.clock() + std::chrono::milliseconds(static_cast<std::int64_t>(duration));
        Value callback(context, JS_DupValue(context, arguments[0]));
        engine.timers.emplace(id, Timer{at, std::move(callback)});

        return JS_NewInt64(context, static_cast<std::int64_t>(id));
    } catch (...) {
        return JS_ThrowOutOfMemory(context);
    }
}

JSValue JavaScriptRuntime::State::Engine::clear_timer(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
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

JSValue JavaScriptRuntime::State::Engine::loss_epoch(JSContext* context, JSValueConst, int, JSValueConst*) noexcept {
    const auto& engine = *static_cast<Engine*>(JS_GetContextOpaque(context));
    return JS_NewBigUint64(context, engine.owner.loss_epoch.load());
}

JSValue JavaScriptRuntime::State::Engine::expired(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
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

JSValue JavaScriptRuntime::State::Engine::log(JSContext* context, JSValueConst, int count, JSValueConst* arguments) noexcept {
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

void JavaScriptRuntime::State::Engine::rejection(JSContext* context, JSValueConst promise, JSValueConst reason, bool handled, void* opaque) noexcept {
    auto& engine = *static_cast<Engine*>(opaque);

    for (auto entry = engine.rejections.begin(); entry != engine.rejections.end(); ++entry) {
        if (JS_IsStrictEqual(context, entry->first.get(), promise)) {
            if (handled) {
                engine.rejections.erase(entry);
            }

            return;
        }
    }

    if (handled) {
        return;
    }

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
