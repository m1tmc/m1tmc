// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "control/ProgramTrace.hpp"

#include <cstdio>

using m1tmc::ProgramTrace;
using m1tmc::ProgramTraceEntry;
using m1tmc::test::require;
using nlohmann::json;

namespace {

void test_preview_bounds() {
    const std::string text = std::string(127, 'x') + "é";
    const std::string error = std::string(511, 'x') + "é";
    const auto string = ProgramTraceEntry::preview(text, "string", error);

    require(
        string.value == std::string(127, 'x') &&
        string.value_size == text.size() &&
        string.error == std::string(511, 'x') &&
        string.truncated,
        "Text and error previews must truncate at UTF-8 boundaries while retaining the original value size."
    );
    require(!string.value.dump().empty(), "Truncated strings must remain serializable UTF-8.");

    const auto prefix = std::string(1011, 'a');
    require(ProgramTrace::bounded_line(prefix + "星" + std::string(12, 'b')) == prefix + " [truncated]", "Clipping a retained line must preserve UTF-8 and signal lost text.");
    require(ProgramTrace::bounded_line(text) == text, "Keep complete trace lines unchanged.");

    const auto list = ProgramTraceEntry::preview(json::array_t(1000, 7), "list");
    const auto bytes = ProgramTraceEntry::preview(json::array_t(1000, 7), "bytes");

    require(
        list.truncated &&
        list.value.is_array() &&
        list.value.size() < 32 &&
        list.value_size == 1000 &&
        bytes.value == list.value &&
        bytes.type == "bytes",
        "List and byte previews must share the node bound without losing their distinct types or original sizes."
    );

    const auto nested = ProgramTraceEntry::preview(json::parse("[[[[5,[6],{\"leaf\":7}]]]]"), "list");

    require(nested.truncated && nested.value == json::parse("[[[[null,[],{}]]]]"), "Depth truncation must preserve container shapes without retaining deeper values.");

    const json object{{"a", 1}, {std::string(129, 'z'), 2}};
    const auto keys = ProgramTraceEntry::preview(object, "object");

    require(
        keys.truncated &&
        keys.value == json{{"a", 1}} &&
        keys.value_size == 2,
        "Oversized keys must stop the object preview without changing its original member count."
    );
}

void test_packet_preview_metadata() {
    const json packet{
        {"fields", json::array_t(1000, 7)},
        {"payload", json::array_t(1000, 0)},
        {"id", 52},
        {"name", "set_creative_slot"},
        {"direction", "c2s"},
        {"state", "play"},
        {"protocolVersion", 772},
        {"sessionId", "session"},
        {"sequence", "42"},
        {"protocolGeneration", "3"},
        {"payloadSize", 1000},
        {"origin", "received"}
    };
    const auto entry = ProgramTraceEntry::preview(packet, "object");

    require(
        entry.truncated &&
        entry.value_size == packet.size() &&
        entry.value.at("fields").size() < 32,
        "Packet fields must remain bounded independently of identity metadata."
    );

    for (const auto* key :
        {"id", "name", "direction", "state", "protocolVersion", "sessionId", "sequence", "protocolGeneration", "payloadSize", "origin"}) {
        require(entry.value.at(key) == packet.at(key), "Packet provenance must survive exhaustion of the ordinary preview node budget.");
    }
}

void test_entry_retention() {
    ProgramTrace trace;

    for (std::size_t index = 0; index < 260; ++index) {
        auto entry = ProgramTraceEntry::preview(index, "number");
        entry.line = 10;
        entry.step = index;
        entry.kind = "condition";
        entry.loops = json::array({json{{"line", 4}, {"index", index}}});
        trace.append(std::move(entry));
    }

    require(
        !trace.entries.empty() &&
        trace.entries.size() < 256 &&
        trace.omitted == 260 - trace.entries.size() &&
        trace.bytes <= 64 * 1024,
        "Per-entry byte accounting must bound the entry count and retain the earliest evaluations."
    );

    for (std::size_t index = 0; index < trace.entries.size(); ++index) {
        const auto& entry = trace.entries[index];

        require(
            entry.line == 10 &&
            entry.step == index &&
            entry.value == index &&
            entry.loops[0]["index"] == index,
            "Retention must preserve execution order and source and loop provenance."
        );
    }

    const auto omitted = trace.omitted;
    auto failure = ProgramTraceEntry::preview(nullptr, "number", "Division by zero.");
    failure.kind = "expression";
    failure.line = 20;
    failure.path = "/inputs/0";
    trace.append(failure);
    failure.line = 21;
    failure.path.clear();
    trace.append(std::move(failure));

    require(
        trace.omitted == omitted + 2 &&
        trace.failure_line == 20 &&
        trace.failure_path == "/inputs/0",
        "A full trace must retain the first failing expression location independently of preview retention."
    );
}

void test_byte_retention() {
    ProgramTrace trace;
    const auto large = ProgramTraceEntry::preview(json::array_t(1000, std::string(128, 'x')), "list");

    for (unsigned index = 0; index < 20; ++index) {
        trace.append(large);
    }

    require(
        !trace.entries.empty() &&
        trace.entries.size() < 20 &&
        trace.omitted > 0 &&
        trace.bytes <= 64 * 1024,
        "Large previews must exhaust the byte budget with fewer retained entries."
    );

    const auto entries = trace.entries.size();
    const auto bytes = trace.bytes;
    const auto omitted = trace.omitted;
    auto failure = ProgramTraceEntry::preview(nullptr, "number", "Unavailable value.");
    failure.kind = "expression";
    failure.line = 30;
    failure.path = std::string(64 * 1024, 'x');
    trace.append(std::move(failure));

    require(
        trace.entries.size() == entries &&
        trace.bytes == bytes &&
        trace.omitted == omitted + 1 &&
        trace.failure_line == 30,
        "An entry exceeding the remaining byte budget must preserve failure attribution without consuming retention bytes."
    );

    trace.append(ProgramTraceEntry::preview(true, "boolean"));

    require(
        trace.entries.size() == entries + 1 &&
        trace.entries.back().value == true &&
        trace.bytes <= 64 * 1024,
        "An oversized entry must not prevent a later smaller preview from fitting the remaining budget."
    );
}

}

int main() {
    try {
        test_preview_bounds();
        test_packet_preview_metadata();
        test_entry_retention();
        test_byte_retention();
        std::puts("PASS: bounded value previews, packet provenance, trace retention and failure locations");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());

        return 1;
    }
}
