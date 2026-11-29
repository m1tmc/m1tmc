// SPDX-License-Identifier: MPL-2.0

#include "scripting/JavaScriptModules.hpp"

#include "scripting/JavaScriptEngine.hpp"

#include <algorithm>
#include <fstream>
#include <string_view>

namespace m1tmc {

using std::string;
using std::string_view;
using std::unexpected;
using std::filesystem::path;

namespace {

bool javascript_file(const path& file) {
    return file.extension() == ".js" || file.extension() == ".mjs";
}

}

JavaScriptModules::JavaScriptModules(std::size_t file_limit, std::size_t byte_limit, std::size_t source_limit)
    : file_limit(file_limit), byte_limit(byte_limit), source_limit(source_limit) {
}

std::expected<string, string> JavaScriptModules::open_entry(const path& file) {
    std::error_code error;
    const auto resolved = std::filesystem::canonical(file, error);

    if (error) {
        return unexpected("Could not open JavaScript file '" + file.generic_string() + "': " + error.message());
    }

    root = resolved.parent_path();
    const auto source = read(resolved.generic_string());
    if (!source) {
        return unexpected(source.error());
    }

    return resolved.generic_string();
}

std::expected<string, string> JavaScriptModules::resolve(const string& base, const string& name) const {
    if (root.empty() || !sources.contains(base)) {
        return unexpected("Local imports require a file-backed entry loaded with load_file");
    }

    if (
        name.size() > 1024 ||
        (!name.starts_with("./") && !name.starts_with("../")) ||
        name.find_first_of("\\:?#") != string::npos ||
        !javascript_file(path(name))
    ) {
        return unexpected("Only explicit relative .js/.mjs imports are supported");
    }

    std::error_code error;
    const auto resolved = std::filesystem::weakly_canonical(path(base).parent_path() / path(name), error);

    if (error) {
        return unexpected("Could not resolve local module: " + error.message());
    }

    const auto relative = resolved.lexically_relative(root);
    if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") {
        return unexpected("Module resolves outside the entry directory");
    }

    const auto result = resolved.generic_string();
    if (result.size() > 1024 || !javascript_file(resolved)) {
        return unexpected("Resolved module path must name a .js/.mjs file within 1024 bytes");
    }

    return result;
}

std::expected<const string*, string> JavaScriptModules::read(const string& name) {
    const auto cached = sources.find(name);
    if (cached != sources.end()) {
        return &cached->second;
    }

    if (sources.size() >= file_limit) {
        return unexpected("JavaScript source file count limit reached while loading '" + name + "'");
    }

    std::error_code error;
    if (!std::filesystem::is_regular_file(path(name), error) || error) {
        return unexpected("JavaScript source must be a readable regular file: " + name);
    }

    const auto available = std::min(source_limit, byte_limit - bytes);
    std::ifstream input(path(name), std::ios::binary);
    if (!input) {
        return unexpected("Could not open JavaScript file: " + name);
    }

    string contents(available + 1, '\0');
    input.read(contents.data(), static_cast<std::streamsize>(contents.size()));
    contents.resize(static_cast<std::size_t>(input.gcount()));
    if (input.bad() || !input.eof()) {
        return unexpected("Could not read JavaScript source or source byte limit reached: " + name);
    }
    if (contents.size() > available) {
        return unexpected("JavaScript source byte limit reached: " + name);
    }

    const auto size = contents.size();
    const auto inserted = sources.emplace(name, std::move(contents));
    bytes += size;

    return &inserted.first->second;
}

string JavaScriptModules::file_url(const string& name) {
    constexpr string_view hex = "0123456789ABCDEF";
    constexpr string_view unescaped = "/-._~:";

    string result = "file://";
    if (!name.starts_with('/')) {
        result += '/';
    }

    for (const unsigned char character : name) {
        const bool plain =
            (character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') ||
            unescaped.find(character) != string_view::npos;

        if (plain) {
            result += static_cast<char>(character);
        } else {
            result += '%';
            result += hex[character >> 4];
            result += hex[character & 15];
        }
    }

    return result;
}

char* JavaScriptRuntime::State::Engine::normalize_module(JSContext* context, const char* base, const char* name, void* opaque) noexcept {
    auto& engine = *static_cast<Engine*>(opaque);

    try {
        FileWork work(engine);
        std::size_t length = 0;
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

int JavaScriptRuntime::State::Engine::check_import_attributes(JSContext* context, void*, JSValueConst attributes) noexcept {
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

bool JavaScriptRuntime::State::Engine::set_import_meta(JSValueConst compiled, const string& name, bool main) {
    auto* module = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(compiled));
    Value meta(context, JS_GetImportMeta(context, module));

    const auto url = JavaScriptModules::file_url(name);
    Value value(context, JS_NewStringLen(context, url.data(), url.size()));

    return
        !JS_IsException(meta.get()) &&
        !JS_IsException(value.get()) &&
        JS_SetPropertyStr(context, meta.get(), "url", JS_DupValue(context, value.get())) >= 0 &&
        JS_SetPropertyStr(context, meta.get(), "main", JS_NewBool(context, main)) >= 0;
}

JSModuleDef* JavaScriptRuntime::State::Engine::load_module(JSContext* context, const char* name, void* opaque, JSValueConst) noexcept {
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

}
