// SPDX-License-Identifier: MPL-2.0

#include "NativeOperations.hpp"

#include "codec/Binary.hpp"
#include "codec/Hex.hpp"
#include "codec/MinecraftCompression.hpp"
#include "codec/Utf8.hpp"
#include "crypto/Crypto.hpp"

#include <openssl/evp.h>
#include <zlib.h>

#include <set>

namespace m1tmc::native {

using std::byte;
using std::vector;

string base64(std::span<const byte> data) {
    if (data.empty()) {
        return {};
    }

    const auto size = 4 * ((data.size() + 2) / 3);
    string result(size + 1, '\0');
    const auto length = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(result.data()), reinterpret_cast<const unsigned char*>(data.data()), static_cast<int>(data.size()));

    if (length != static_cast<int>(size)) {
        throw std::invalid_argument("Base64 encoding failed.");
    }

    result.resize(size);

    return result;
}

vector<byte> unbase64(const string& text) {
    if (text.empty()) {
        return {};
    }

    if (text.size() % 4) {
        throw std::invalid_argument("Expected complete Base64 groups.");
    }

    vector<byte> data(text.size() / 4 * 3);
    const auto length = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(data.data()), reinterpret_cast<const unsigned char*>(text.data()), static_cast<int>(text.size()));

    if (length != static_cast<int>(data.size())) {
        throw std::invalid_argument("Invalid Base64.");
    }

    const size_t padding = text.ends_with("==") ? 2 : text.ends_with('=') ? 1 : 0;
    data.resize(data.size() - padding);

    if (base64(data) != text) {
        throw std::invalid_argument("Expected canonical padded Base64.");
    }

    return data;
}

namespace {

json parse_json(const string& text) {
    if (text.contains('\0')) {
        throw std::invalid_argument("Unexpected zero byte in JSON.");
    }

    vector<std::set<string>> keys;
    auto result = json::parse(text, [&](int depth, json::parse_event_t event, json& item) {
        if (depth > static_cast<int>(MAXIMUM_NATIVE_VALUE_DEPTH)) {
            throw std::invalid_argument("JSON exceeds the nesting limit.");
        }

        if (event == json::parse_event_t::object_start) {
            keys.emplace_back();
        } else if (event == json::parse_event_t::object_end) {
            keys.pop_back();
        } else if (event == json::parse_event_t::key && !keys.back().insert(text_of(item)).second) {
            throw std::invalid_argument("Duplicate JSON key.");
        }

        return true;
    }, false);

    if (result.is_discarded() || (!result.is_null() && program_input_type(result).empty())) {
        throw std::invalid_argument("Invalid JSON or unsupported value.");
    }

    return result;
}

}

json encoding(string_view name, const json& args, ProgramWork& work) {
    const auto& value = args[0];

    if (name == "to_json") {
        if (const auto valid = validate_program_native_value(value); !valid) {
            throw std::invalid_argument(valid.error());
        }

        return value.dump();
    }

    if (name == "parse_json") {
        return parse_json(text_of(value));
    }

    if (name == "unhex") {
        return byte_array(checked(decode_hex(text_of(value), MAXIMUM_NATIVE_BYTE_VALUE_BYTES)));
    }

    if (name == "unbase64") {
        return byte_array(unbase64(text_of(value)));
    }

    if (name == "utf8") {
        const auto bytes = std::as_bytes(std::span(text_of(value)));

        if (!valid_utf8(bytes)) {
            throw std::invalid_argument("Invalid UTF-8.");
        }

        return byte_array(bytes);
    }

    if (name == "encode_uuid") {
        return byte_array(checked(encode_uuid_value(text_of(value))));
    }

    const auto data = bytes_of(value);

    if (name == "decode_uuid") {
        if (data.size() != 16) {
            throw std::invalid_argument("Expected 16 UUID bytes.");
        }

        return uuid_text(std::span(data).first<16>());
    }

    if (name == "from_utf8") {
        if (!valid_utf8(data)) {
            throw std::invalid_argument("Invalid UTF-8.");
        }

        return data.empty() ? string{} : string(reinterpret_cast<const char*>(data.data()), data.size());
    }

    if (name == "base64") {
        return base64(data);
    }

    if (name == "hex") {
        string result;
        append_hex(result, data);

        return result;
    }

    if (name == "sha256") {
        const auto hash = sha256_digest(data);

        if (!hash) {
            throw std::invalid_argument("SHA-256 failed.");
        }

        return byte_array(*hash);
    }

    if (name == "crc32") {
        return ::crc32(0, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size()));
    }

    work.charge(MAXIMUM_NATIVE_BYTE_VALUE_BYTES);
    const auto result = name == "zlib_compress"
        ? compress_zlib_payload(data)
        : decompress_zlib_payload(data, std::nullopt, MAXIMUM_NATIVE_BYTE_VALUE_BYTES);

    if (!result) {
        throw std::invalid_argument("Invalid zlib stream or output exceeds 4096 bytes.");
    }

    return byte_array(*result);
}

}
