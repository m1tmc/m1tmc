// SPDX-License-Identifier: MPL-2.0

#include "PacketTestRunTestSupport.hpp"
#include "control/Program.hpp"
#include "control/ProgramValue.hpp"
#include "control/PacketVariationWorkspace.hpp"
#include "control/PacketHex.hpp"
#include "control/PacketVariation.hpp"
#include "control/PacketVariantArchive.hpp"
#include "control/PacketVariantInspection.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#ifdef M1TMC_TEST_TUI
#include "ui/TuiTestSupport.hpp"
#include "ui/workspaces/TuiPacketTesting.hpp"
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>

using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::test::require;

namespace {

using m1tmc::test::test_results::slot_variation_source;

#ifdef M1TMC_TEST_TUI
using m1tmc::PacketDraft;
using m1tmc::TuiPacketTesting;
using m1tmc::test::render_test_page;
using m1tmc::test::screen_lines;
using m1tmc::test::screen_width;
using m1tmc::test::contains_line;
using m1tmc::test::type_keys;
#endif

using m1tmc::capture_program_value;
using m1tmc::encode_packet_hex;
using m1tmc::generate_packet_variants;
using m1tmc::load_packet_variants;
using m1tmc::PacketVariationWorkspace;
using m1tmc::packet_variant_script;
using m1tmc::PacketDirection;
using m1tmc::PacketDraftStore;
using m1tmc::PacketHistoryEntry;
using m1tmc::PacketVariantBatch;
using m1tmc::PacketVariationMode;
using m1tmc::PacketVariationSettings;
using m1tmc::PacketVariationSource;
using m1tmc::PacketVariantStatus;
using m1tmc::parse_program;
using m1tmc::parse_packet_variation_settings;
using m1tmc::parse_packet_variants;
using m1tmc::ProtocolState;
using m1tmc::save_packet_variant_script;
using m1tmc::save_packet_variants;
using m1tmc::serialize_packet_variants;
using m1tmc::test::v772::find_play_packet_identifier;
using m1tmc::test::v772::SERVERBOUND_PLAY_PACKET_NAMES;
using nlohmann::json;
using std::byte;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;

PacketVariationSource opaque(size_t bytes = 3) {
    PacketVariationSource source{
        1,
        82,
        {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient},
        {0x7fffffff, vector<byte>(bytes, byte{0})}
    };

    for (size_t index = 0; index < bytes; ++index) {
        source.packet.payload[index] = static_cast<byte>((index % 255) + 1);
    }

    return source;
}

PacketVariationSettings recipe(string_view text) {
    const auto result = parse_packet_variation_settings(text);

    require(result.has_value(), result ? "" : result.error());

    return *result;
}

PacketVariantBatch generated(const PacketVariationSource& source, string_view specification) {
    const auto result = generate_packet_variants(source, recipe(specification));

    require(result.has_value(), result ? "" : result.error());

    return *result;
}

void test_field_values() {
    auto source = slot_variation_source();
    const auto batch = generated(source, "field slotId -1,0,2,8,9,32768");

    require(batch.cases.size() == 6, "Every requested value must remain visible, including rejected values.");
    require(
        batch.cases[0].status == PacketVariantStatus::Rejected &&
        batch.cases[4].status == PacketVariantStatus::Rejected &&
        batch.cases[5].status == PacketVariantStatus::Rejected,
        "Semantic and wire-range failures must be rejected."
    );
    require(batch.cases[1].status == PacketVariantStatus::Validated && encode_packet_hex(batch.cases[1].packet->payload) == "0000", "A valid zero slot must be encoded.");
    require(batch.cases[2].status == PacketVariantStatus::Unchanged && batch.cases[3].status == PacketVariantStatus::Validated, "Baseline and edited cases must be distinguished.");
    require(!batch.cases[5].packet && !batch.cases[5].reason.empty(), "Unencodable values must retain their reason without invented bytes.");

    for (const auto& item : batch.cases) {
        if (item.packet) {
            require(item.packet->identifier == source.packet.identifier && item.packet->payload.size() == 2, "Field cases must preserve the packet envelope.");
        }
    }

    source.packet.payload[1] = byte{7};

    require(encode_packet_hex(batch.source.packet.payload) == "0002", "Preview must own its source independently.");
    require(m1tmc::describe_packet_variant_case(batch, 2).find("offset 1: 02 -> 00") != string::npos, "Inspection must associate source and candidate bytes.");
    require(m1tmc::describe_packet_variant_case(batch, 0).find("test case is missing") != string::npos, "Invalid indices must not dereference cases.");

    const auto boundaries = generated(slot_variation_source(), "field slotId boundaries");

    require(std::any_of(boundaries.cases.begin(), boundaries.cases.end(), [](const auto& item) {
        return item.change == "slotId=32768" && item.status == PacketVariantStatus::Rejected;
    }), "Wire-boundary previews must include a rejected neighbor.");
    require(!generate_packet_variants(slot_variation_source(), recipe("field missing 1")), "Missing fields must reject the whole recipe.");
    require(!generate_packet_variants(opaque(), recipe("field x 1")), "Opaque packets must not get invented typed fields.");
}

void test_float_and_packed_fields() {
    PacketVariationSource position{
        1,
        83,
        {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ClientToServer},
        {find_play_packet_identifier(SERVERBOUND_PLAY_PACKET_NAMES, "position"), vector<byte>(25, byte{0})}
    };
    const auto floating = generated(position, "field x -1,0,100.5");

    require(
        floating.cases[0].status == PacketVariantStatus::Validated &&
        floating.cases[1].status == PacketVariantStatus::Unchanged &&
        floating.cases[2].status == PacketVariantStatus::Validated,
        "Finite coordinate values must support field previews."
    );

    const auto x = capture_program_value(*floating.cases[2].packet, position.context, "x");
    const auto y = capture_program_value(*floating.cases[2].packet, position.context, "y");

    require(
        x &&
        *x == 100.5 &&
        y &&
        *y == 0,
        "A coordinate mutation must leave neighboring coordinates unchanged."
    );

    const auto float_boundaries = generated(position, "field x boundaries");

    require(float_boundaries.cases.size() >= 6, "Floating-point boundaries must include finite extremes and small values.");

    PacketVariationSource digging{1, 84, position.context, {find_play_packet_identifier(SERVERBOUND_PLAY_PACKET_NAMES, "block_dig"), vector<byte>(11, byte{0})}};
    const auto packed = generated(digging, "field location.x -33554432,33554431,33554432");

    require(
        packed.cases[0].status == PacketVariantStatus::Validated &&
        packed.cases[1].status == PacketVariantStatus::Validated &&
        packed.cases[2].status == PacketVariantStatus::Rejected,
        "Packed signed positions must respect their actual bit width."
    );

    const auto z = capture_program_value(*packed.cases[1].packet, digging.context, "location.z");

    require(z && *z == 0, "Packed mutations must preserve adjacent fields.");
}

void test_reproducible_bytes() {
    const auto source = opaque();
    const auto batch = generated(source, "bytes 4 772");
    const vector<string> golden{"d90203", "016d03", "011003", "630203"};

    for (size_t index = 0; index < golden.size(); ++index) {
        require(batch.cases[index].packet && encode_packet_hex(batch.cases[index].packet->payload) == golden[index], "Seeded byte cases must match the stable corpus across platforms.");
        require(batch.cases[index].status == PacketVariantStatus::Opaque, "Unknown layouts must remain explicitly opaque.");
        require(batch.cases[index].packet->identifier == source.packet.identifier, "Byte mutation must not change the packet ID.");
    }

    const auto repeated = generated(source, "bytes 4 772");

    require(serialize_packet_variants(batch) == serialize_packet_variants(repeated), "Same source and recipe must reproduce the whole batch.");

    auto other_origin = source;
    other_origin.draft_id = 9;
    other_origin.source_sequence = 900;

    require(generated(other_origin, "bytes 4 772").id == batch.id, "Case identity must not depend on local draft or history IDs.");
    require(generated(source, "bytes 4 773").id != batch.id, "Different seeds must change the batch identity.");

    other_origin.packet.payload[0] ^= byte{1};

    require(generated(other_origin, "bytes 4 772").id != batch.id, "Changed source bytes must change the batch identity.");

    const auto fixed = generated(source, "bytes 64 18446744073709551615 1");
    std::set<string> unique;

    for (const auto& item : fixed.cases) {
        require(
            item.packet->payload[0] == byte{1} &&
            item.packet->payload[2] == byte{3} &&
            item.packet->payload[1] != byte{2},
            "Fixed-offset cases must change exactly the requested byte."
        );

        unique.insert(encode_packet_hex(item.packet->payload));
    }

    require(unique.size() == 64, "Byte cases must be distinct within a batch.");
    require(!generate_packet_variants(opaque(0), recipe("bytes 1 0")), "Empty sources have no byte to mutate.");
    require(!generate_packet_variants(source, recipe("bytes 1 0 3")), "Offsets outside the source must fail.");
}

void test_quoted_text_values() {
    const m1tmc::PacketContext context{47, ProtocolState::Play, PacketDirection::ClientToServer};
    const auto names = m1tmc::get_play_packet_names(context);
    const auto name = std::ranges::find(names, "chat");

    require(name != names.end(), "The legacy chat fixture must resolve through its actual protocol registry.");

    const auto original = m1tmc::test::encode_minecraft_string("before");
    const PacketVariationSource source{1, 1, context, {static_cast<std::int32_t>(name - names.begin()), original}};
    const auto parsed = parse_packet_variation_settings(R"(field message "hello, world","quoted \"word\"")");

    require(parsed && parsed->values.size() == 2, "Commas inside JSON-quoted text must remain in one candidate value.");

    const auto batch = generate_packet_variants(source, *parsed);

    require(
        batch &&
        batch->cases.size() == 2 &&
        batch->cases.front().packet &&
        batch->cases.front().packet->payload == m1tmc::test::encode_minecraft_string("hello, world") &&
        batch->cases.back().packet &&
        batch->cases.back().packet->payload == m1tmc::test::encode_minecraft_string("quoted \"word\"") &&
        source.packet.payload == original,
        "Quoted text generation must preserve complete strings and leave the source unchanged."
    );

    const auto round_trip = parse_packet_variation_settings(m1tmc::packet_variation_settings_text(*parsed));

    require(round_trip && round_trip->values == parsed->values, "Text values with delimiters must survive recipe presentation and reloading.");
}

void test_limits_and_parser() {
    for (const string_view text : {
        "",
        "shell echo",
        "bytes 0 1",
        "bytes 65 1",
        "bytes 2 -1",
        "bytes 2 18446744073709551616",
        "bytes 2 1 -1",
        "bytes 2 1 4096",
        "bytes 2 1 0 extra",
        "field slotId",
        "field slotId 0,",
        "field slotId ,1",
        "field slotId 1\n2"
    }) {
        require(!parse_packet_variation_settings(text), "Invalid recipes must fail before generation.");
    }

    require(!parse_packet_variation_settings(string(8193, 'a')), "Recipe input must be bounded.");

    string too_many = "field slotId 0";

    for (size_t index = 0; index < 64; ++index) {
        too_many += ",0";
    }

    require(!parse_packet_variation_settings(too_many), "Explicit values must share the 64-case limit.");
    require(!generate_packet_variants(opaque(4097), recipe("bytes 1 0")), "Oversized sources must fail without truncation.");

    auto source = slot_variation_source();
    source.context.protocol_version = m1tmc::test::UNREGISTERED_PROTOCOL;

    require(!generate_packet_variants(source, recipe("bytes 1 0")), "Unsupported contexts must not silently use protocol-772 definitions.");

    source = slot_variation_source();
    source.packet.payload = {byte{0}, byte{9}};

    require(!generate_packet_variants(source, recipe("bytes 1 0")), "Invalid known source packets must fail.");

    auto invalid = recipe("bytes 1 0");
    invalid.mode = static_cast<PacketVariationMode>(100);

    require(!generate_packet_variants(slot_variation_source(), invalid), "Unknown recipe enums must fail.");
}

void test_workspace() {
    PacketDraftStore drafts;
    const auto source = slot_variation_source();
    const auto id = drafts.create({source.source_sequence, source.context, source.packet, false});

    require(id.has_value(), "Fixture draft must exist.");

    PacketVariationWorkspace workspace;
    const auto first = workspace.generate(drafts, *id, recipe("field slotId 0,9"));

    require(
        first &&
        drafts.snapshot().size() == 1 &&
        drafts.find(*id)->packet.payload == source.packet.payload,
        "Preview must not change drafts or add sends."
    );
    require(drafts.edit(*id, {byte{0}, byte{7}}).has_value(), "Source draft must remain independently editable.");

    const auto staged = workspace.stage(drafts, first->id, 1);

    require(
        staged &&
        drafts.find(*staged)->packet.payload == vector<byte>{byte{0}, byte{0}} &&
        drafts.find(*staged)->original_payload == source.packet.payload,
        "Copying a case must retain its generation-time baseline for comparison."
    );

    const auto count = drafts.snapshot().size();

    require(!workspace.stage(drafts, first->id, 2) && drafts.snapshot().size() == count, "Rejected cases must never create drafts.");
    require(!workspace.generate(drafts, *id, recipe("field missing 1")) && workspace.snapshot()->id == first->id, "Failed generation must preserve the previous preview.");

    const auto second = workspace.generate(drafts, *id, recipe("field slotId 1"));

    require(second && !workspace.stage(drafts, first->id, 1), "Stale preview identities must not promote a different batch.");
    require(drafts.erase(*id) && workspace.stage(drafts, second->id, 1).has_value(), "Stored source bytes must survive deletion of the original draft.");

    workspace.clear();

    require(!workspace.snapshot() && !workspace.stage(drafts, second->id, 1), "Session cleanup must discard its mutation workspace.");

    PacketDraftStore bounded(2, 12);
    PacketHistoryEntry action{
        85,
        source.context,
        {find_play_packet_identifier(SERVERBOUND_PLAY_PACKET_NAMES, "entity_action"), {byte{1}, byte{0}, byte{0}}},
        false
    };
    const auto original = bounded.create(action);

    require(original.has_value(), "VarInt fixture must fit the initial draft budget.");

    const auto growing = workspace.generate(bounded, *original, recipe("field entityId 128"));

    require(growing && growing->cases.front().status == PacketVariantStatus::Validated, "VarInt growth should produce a valid preview.");
    require(
        !workspace.stage(bounded, growing->id, 1) &&
        bounded.snapshot().size() == 1 &&
        bounded.find(*original)->packet.payload == action.packet.payload,
        "Failed promotion must roll back the temporary draft and preserve its source."
    );
}

void test_archive_and_scripts(const std::filesystem::path& directory) {
    const auto batch = generated(slot_variation_source(), "field slotId -1,0,2,8,9,32768");
    const auto serialized = serialize_packet_variants(batch);

    require(serialized.has_value(), "Batch should serialize.");

    const auto parsed = parse_packet_variants(*serialized);

    require(parsed && serialize_packet_variants(*parsed) == serialized, "Archives must regenerate source, recipe, cases and validation exactly.");

    const auto original = json::parse(*serialized);
    auto duplicate = original.dump();
    duplicate.insert(1, "\"schema_version\":1,");

    require(!parse_packet_variants(duplicate), "Duplicate fields must fail archive verification.");

    const auto truncated = parse_packet_variants(R"({"source":"private value)");
    require(!truncated && !truncated.error().contains("private value"), "Invalid JSON diagnostics must not quote the archive.");

    require(!parse_packet_variants(*serialized + '\0' + "trailing bytes"), "A null byte must not hide trailing archive data.");

    auto legacy = original;

    for (auto& item : legacy["cases"]) {
        if (item["reason"] == "Current payload and layout validators passed; Minecraft acceptance is unverified.") {
            item["reason"] = "Current typed and layout validators passed; Minecraft acceptance is unverified.";
        }
    }

    const auto imported = parse_packet_variants(legacy.dump());

    require(imported && serialize_packet_variants(*imported) == serialized, "Historical validation labels must reopen as the same verified batch.");

    for (int change = 0; change < 9; ++change) {
        auto document = original;

        if (change == 0) {
            document["cases"][0]["status"] = "validated";
        }

        if (change == 1) {
            document["cases"][1]["payload_hex"] = "0008";
        }

        if (change == 2) {
            document["batch_id"] = string(64, '0');
        }

        if (change == 3) {
            document["recipe"]["values"][0] = "1";
        }

        if (change == 4) {
            document["recipe"]["count"] = 999999999;
        }

        if (change == 5) {
            document["source"]["protocol"] = m1tmc::test::UNREGISTERED_PROTOCOL;
        }

        if (change == 6) {
            document["source"]["direction"] = "wrong";
        }

        if (change == 7) {
            document["generator"] = "future";
        }

        if (change == 8) {
            document["cases"].erase(0);
        }

        require(!parse_packet_variants(document.dump()), "Changed archive claims must fail regeneration.");
    }

    auto inconsistent = batch;
    inconsistent.cases[0].status = PacketVariantStatus::Validated;

    require(!serialize_packet_variants(inconsistent) && !packet_variant_script(inconsistent), "Inconsistent in-memory results must not be exported.");

    auto changed_identifier = batch;
    changed_identifier.cases[1].packet->identifier = 0x7fffffff;

    require(!serialize_packet_variants(changed_identifier), "Archives must reject candidate IDs that differ from their source.");
    require(!packet_variant_script(changed_identifier), "Scripts must not export a candidate under an unvalidated packet ID.");
    require(!save_packet_variant_script(directory / "invalid-id.m1t", changed_identifier) && !std::filesystem::exists(directory / "invalid-id.m1t"), "Rejected exports must not create a file.");

    auto invalid_status = batch;
    invalid_status.cases[4].status = static_cast<PacketVariantStatus>(100);

    require(invalid_status.cases[4].packet.has_value(), "The rejected slot fixture must retain inspectable candidate bytes.");
    require(!m1tmc::packet_variant_can_stage(invalid_status.cases[4]), "Unknown statuses must never make a rejected case stageable.");
    require(!serialize_packet_variants(invalid_status) && !packet_variant_script(invalid_status), "Exports must verify the actual validation status rather than its display label.");
    require(!parse_packet_variants(string(1024 * 1024 + 1, ' ')), "Archives must respect the file byte limit.");
    require(!parse_packet_variants(string(40, '[') + "0" + string(40, ']')), "Deep JSON must stop within its parsing budget.");

    const auto file = directory / "cases.json";

    require(save_packet_variants(file, batch).has_value() && load_packet_variants(file).has_value(), "Files must persist and verify their batch.");

    auto aliased = file.native();
    aliased.push_back(std::filesystem::path::value_type{});
    aliased += std::filesystem::path("suffix").native();

    require(!load_packet_variants(aliased), "A null character in a path must not select a different archive.");

    const auto non_file = load_packet_variants(directory);

    require(!non_file && non_file.error().contains("regular file"), "Non-regular paths must be rejected before reading an archive.");
    require(!save_packet_variants(file, generated(slot_variation_source(), "field slotId 1")) && load_packet_variants(file)->id == batch.id, "Saving must never replace an existing file.");

    const auto text = packet_variant_script(batch);

    require(text.has_value(), "Non-rejected cases must export to the existing script language.");

    const auto checked = parse_program(*text);

    require(checked && checked->sends == 3, "Script export must omit rejected cases and preserve the baseline control.");
    require(text->find("0009") == string::npos && text->find("0008") != string::npos, "Rejected payloads must not enter exported scripts.");

    const auto script = directory / "cases.m1t";

    require(save_packet_variant_script(script, batch).has_value() && !save_packet_variant_script(script, batch), "Script files must also avoid overwriting.");
    require(!packet_variant_script(generated(slot_variation_source(), "field slotId 9")), "All-rejected batches must not export empty scripts.");
    require(!packet_variant_script(generated(opaque(4096), "bytes 64 0")), "Script size overflow must fail rather than truncate a campaign.");
}

#ifdef M1TMC_TEST_TUI
void test_tui(const std::filesystem::path& directory) {
    PacketDraftStore drafts;
    const auto original = slot_variation_source();
    const auto id = drafts.create({original.source_sequence, original.context, original.packet, false});

    require(id.has_value(), "TUI source fixture should exist.");

    PacketVariationWorkspace workspace;
    unsigned generated_count = 0;
    unsigned stage_count = 0;
    bool active = true;
    TuiPacketTesting ui({
        [&](auto session, auto draft, const auto& specification) -> std::expected<PacketVariantBatch,
        string> {
            require(session == 1, "Generation must keep the original session.");

            ++generated_count;

            if (!active) {
                return std::unexpected("Session is no longer active.");
            }

            return workspace.generate(drafts, draft, specification);
        },
        [&](auto session, string_view batch, auto index) -> std::expected<std::uint64_t,
        string> {
            require(session == 1, "Promotion must keep the original session.");

            ++stage_count;

            if (!active) {
                return std::unexpected("Session is no longer active.");
            }

            return workspace.stage(drafts, batch, index);
        }

    },
        directory / "scripts");
    ui.open(1, *drafts.find(*id));
    ui.key('g');
    ui.key(21);
    type_keys(ui, "field slotId 0,9");
    ui.key('\r');
    auto screen = render_test_page(ui.render(30, 160), 160, 30);

    require(
        generated_count == 1 &&
        contains_line(screen, "Packet variation testing") &&
        contains_line(screen, "Schema valid") &&
        contains_line(screen, "Invalid edit"),
        "TUI must show validators and rejected cases without sending."
    );

    ui.key('d');

    require(
        stage_count == 1 &&
        drafts.snapshot().size() == 2 &&
        contains_line(render_test_page(ui.render(30, 160), 160, 30), "Created draft 2"),
        "Copying must create an unsent draft."
    );

    ui.key('u');

    require(contains_line(render_test_page(ui.render(30, 160), 160, 30), "Bytes | Read-only snapshot |"), "Cases must open the existing byte inspector.");

    ui.key('e');

    require(contains_line(render_test_page(ui.render(30, 160), 160, 30), "Read-only"), "Candidate byte inspection must not edit the batch or source.");

    ui.key('u');
    ui.key('j');
    ui.key('d');

    require(drafts.snapshot().size() == 2 && contains_line(render_test_page(ui.render(30, 160), 160, 30), "Rejected cases"), "TUI must block promotion of rejected cases.");

    ui.key('S');
    ui.key('\r');

    require(contains_line(render_test_page(ui.render(30, 160), 160, 30), "Saved script"), "Script export must save without execution.");

    ui.key('t');
    require(ui.input_active() && ui.render(24, 80).message.empty(), "The timing prompt must clear feedback from the previous export.");
    ui.cancel_input();

    const auto filename = directory / "scripts" / ("mutations-" + workspace.snapshot()->id.substr(0, 12) + ".m1t");

    require(std::filesystem::exists(filename) && m1tmc::load_program(filename)->sends == 1, "Exported scripts must use the saved-script directory and extension.");

    ui.key('w');
    ui.key(21);
    type_keys(ui, (directory / "tui.json").string());
    ui.key('\r');

    require(load_packet_variants(directory / "tui.json").has_value(), "TUI JSON exports must be reproducible archives.");

    ui.key('g');
    ui.key(21);

    for (unsigned char value : string("bytes 1 2\r")) {
        ui.paste(value);
    }

    require(generated_count == 1, "Pasted Enter must not execute a recipe.");

    ui.cancel_input();
    active = false;
    ui.key('k');
    ui.key('d');

    require(contains_line(render_test_page(ui.render(30, 160), 160, 30), "no longer active") && drafts.snapshot().size() == 2, "Closed sessions must not stage new drafts.");

    screen = render_test_page(ui.render(24, 80), 80, 24);

    require(contains_line(screen, "Esc Repeater") && !contains_line(screen, "Esc ends run"), "An idle preview must show how to return to Repeater without implying an active run.");

    for (const auto& line : screen) {
        require(screen_width(line) <= 79, "Mutation view must fit a minimum-size terminal.");
    }

    ui.key(27);

    require(
        !ui.visible &&
        !ui.input_active() &&
        drafts.find(*id)->packet.payload == original.packet.payload,
        "Esc must close the mutation view without altering the source."
    );
}

void test_variant_controls() {
    auto source = slot_variation_source();
    unsigned generations = 0;
    m1tmc::PacketVariationWorkspaceAccess access;
    access.generate = [&](auto, auto, const auto& recipe) -> std::expected<PacketVariantBatch, string> {
        ++generations;

        return generate_packet_variants(source, recipe);
    };
    TuiPacketTesting ui(access);
    ui.open(1, PacketDraft{source.draft_id, source.source_sequence, source.context, source.packet, source.packet.payload});

    for (const auto columns : {80, 120, 160}) {
        const auto page = ui.render(24, columns);

        require(page.secondary.title.empty() && page.primary.compact, "Creating variants must use one compact form rather than empty investigation panes.");

        for (const auto& line : render_test_page(page, columns, 24)) {
            require(screen_width(line) < static_cast<size_t>(columns), "Variant controls must fit supported terminal widths.");
        }
    }

    ui.key('2');
    ui.key('G');
    auto page = ui.render(30, 160);

    require(
        generations == 1 &&
        !ui.input_active() &&
        contains_line(page.primary.lines, "Invalid edit") &&
        contains_line(page.primary.lines, "slotId="),
        "The boundary choice must use real engine values, preserving invalid cases for inspection."
    );
    require(!contains_line(page.secondary.lines, "Source packet") && !contains_line(page.secondary.lines, "Packet variant"), "Default case details must explain the change without complete packet dumps.");

    ui.key('i');

    require(contains_line(ui.render(30, 160).secondary.lines, "Source packet"), "Full original and variant evidence must remain available explicitly.");

    source = opaque();
    ui.open(1, PacketDraft{source.draft_id, source.source_sequence, source.context, source.packet, source.packet.payload});
    page = ui.render(24, 80);

    require(
        contains_line(page.status, "No fully decoded") &&
        std::ranges::none_of(page.sections, [](const auto& action) {
            return (action.key == '1' || action.key == '2') && action.enabled;
        }),
        "Unknown layouts must offer raw-byte variation without pretending to expose editable fields."
    );

    ui.key('\r');
    ui.key(21);
    type_keys(ui, "oops");
    ui.key('\r');

    require(ui.input_active() && ui.render(24, 80).message.contains("whole number"), "Malformed numeric controls must keep the edit visible with actionable feedback.");

    ui.key(21);
    type_keys(ui, "2");
    ui.key('\r');
    ui.key('G');
    page = ui.render(30, 160);

    require(
        generations == 2 &&
        page.primary.lines.size() == 2 &&
        contains_line(page.primary.lines, "Raw layout"),
        "Configured raw-byte variants must retain exact opaque payloads and their validation limitations."
    );
}

#endif

}

int main() {
    const auto serial = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory = std::filesystem::temp_directory_path() / ("m1tmc-mutation-tests-" + std::to_string(serial));
    std::filesystem::create_directory(directory);

    try {
        test_field_values();
        test_float_and_packed_fields();
        test_reproducible_bytes();
        test_quoted_text_values();
        test_limits_and_parser();
        test_workspace();
        test_archive_and_scripts(directory);
#ifdef M1TMC_TEST_TUI
        test_tui(directory);
        test_variant_controls();
#endif
        std::filesystem::remove_all(directory);
        std::cout << "Packet variation tests passed.\n";
    } catch (const std::exception& error) {
        std::filesystem::remove_all(directory);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
