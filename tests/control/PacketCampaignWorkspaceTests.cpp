// SPDX-License-Identifier: MPL-2.0

#include "PacketCampaignTestSupport.hpp"
#include "control/PacketCampaignWorkspace.hpp"
#include "protocol/ProtocolVersion.hpp"
#include "protocol/versions/v772/PacketDefinitions.hpp"

#ifdef M1TMC_TEST_TUI
#include "ui/TuiTestSupport.hpp"
#include "ui/workspaces/TuiCampaigns.hpp"
#include "ui/workspaces/TuiMutations.hpp"
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>

namespace {

using m1tmc::test::campaigns::slot_mutation_source;

#ifdef M1TMC_TEST_TUI
using m1tmc::MutationWorkspaceAccess;
using m1tmc::PacketDraft;
using m1tmc::TuiCampaigns;
using m1tmc::TuiMutations;
using m1tmc::test::render_test_page;
using m1tmc::test::screen_lines;
using m1tmc::test::screen_width;
using m1tmc::test::contains_line;
using m1tmc::test::type_keys;
#endif

using m1tmc::describe_packet_campaign;
using m1tmc::describe_packet_campaign_comparison;
using m1tmc::generate_packet_mutations;
using m1tmc::load_packet_campaign_evidence;
using m1tmc::load_packet_campaign_settings;
using m1tmc::MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8;
using m1tmc::MinecraftPacket;
using m1tmc::PacketCampaignCase;
using m1tmc::PacketCampaignCaseStatus;
using m1tmc::PacketCampaignSettings;
using m1tmc::PacketCampaignSnapshot;
using m1tmc::PacketCampaignStatus;
using m1tmc::PacketCampaignWindowStatus;
using m1tmc::PacketDirection;
using m1tmc::PacketMutationBatch;
using m1tmc::parse_packet_campaign_evidence;
using m1tmc::parse_packet_campaign_settings;
using m1tmc::parse_packet_mutation_recipe;
using m1tmc::PlayPacketEvent;
using m1tmc::ProtocolState;
using m1tmc::record_campaign_response;
using m1tmc::save_packet_campaign_evidence;
using m1tmc::save_packet_campaign_settings;
using m1tmc::serialize_packet_campaign_evidence;
using m1tmc::serialize_packet_campaign_settings;
using m1tmc::test::require;
using nlohmann::json;
using std::byte;
using std::cout;
using std::expected;
using std::function;
using std::size_t;
using std::string;
using std::string_view;
using std::vector;
using std::filesystem::path;

PacketCampaignSettings settings() {
    PacketCampaignSettings value{*parse_packet_mutation_recipe("field slotId 0,1"), {1, 2, 250, 7500, 500}};

    return value;
}

PacketMutationBatch batch() {
    const auto source = slot_mutation_source();

    return *generate_packet_mutations(source, settings().recipe);
}

PacketCampaignSnapshot completed_run() {
    const auto mutations = batch();
    PacketCampaignSnapshot value;
    value.run_id = 1;
    value.session = 7;
    value.capture_session_id = "capture-before";
    value.batch_id = mutations.id;
    value.context = mutations.source.context;
    value.source_sequence = 81;
    value.options = settings().options;
    value.status = PacketCampaignStatus::Completed;

    for (const auto& candidate : mutations.cases) {
        PacketCampaignCase item{};
        item.index = candidate.index;
        item.status = PacketCampaignCaseStatus::Written;
        item.send_sequence = 100 + candidate.index;
        item.packet = candidate.packet;
        item.written_timestamp_unix_us = 1'000'000 + candidate.index;
        item.responses.status = PacketCampaignWindowStatus::Completed;
        item.responses.elapsed_us = 500'000;
        value.cases.push_back(item);
    }

    PlayPacketEvent event;
    event.sequence = 201;
    event.timestamp_unix_us = 1'000'200;
    event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
    event.original.identifier = m1tmc::test::v772::find_play_packet_identifier(m1tmc::test::v772::CLIENTBOUND_PLAY_PACKET_NAMES, "set_slot");
    event.original.payload = {byte{0}, byte{1}, byte{0}, byte{5}, byte{0}};
    value.cases[0].responses.status = PacketCampaignWindowStatus::Open;
    record_campaign_response(value.cases[0].responses, event, 200);
    value.cases[0].responses.status = PacketCampaignWindowStatus::Completed;

    return value;
}

void test_settings(const path& directory) {
    const auto original = settings();
    const auto text = serialize_packet_campaign_settings(original);

    require(text.has_value(), "Valid recipe and full timing settings must serialize.");

    const auto loaded = parse_packet_campaign_settings(*text);

    require(
        loaded &&
        loaded->options.write_timeout_ms == 7500 &&
        loaded->options.response_ms == 500 &&
        serialize_packet_campaign_settings(*loaded) == text,
        "Settings must round trip without losing write timeout, range, recipe or response duration."
    );

    const auto file = directory / "settings.json";

    require(save_packet_campaign_settings(file, original).has_value() && load_packet_campaign_settings(file).has_value(), "Settings must survive file save and load.");
    require(!save_packet_campaign_settings(file, original), "Saving settings must never overwrite an existing file.");

    auto invalid = json::parse(*text);
    invalid["options"]["last_case"] = 0;

    require(!parse_packet_campaign_settings(invalid.dump()), "An invalid case range must be rejected before it is applied.");

    invalid = json::parse(*text);
    invalid["options"]["write_timeout_ms"] = 0;

    require(!parse_packet_campaign_settings(invalid.dump()), "Zero write timeout must remain invalid.");

    invalid = json::parse(*text);
    invalid["options"]["delay_ms"] = 0.5;

    require(!parse_packet_campaign_settings(invalid.dump()), "Timing values must be integers.");

    invalid = json::parse(*text);
    invalid["recipe"] = "bytes 65 0";

    require(!parse_packet_campaign_settings(invalid.dump()), "Loaded recipes must obey the normal mutation bounds.");

    invalid = json::parse(*text);
    invalid["send"] = true;

    require(!parse_packet_campaign_settings(invalid.dump()), "Unknown settings fields must not be ignored.");
    require(!parse_packet_campaign_settings(*text + '\0' + "trailing bytes"), "A null byte must not hide trailing data in settings.");
    require(!parse_packet_campaign_settings(string(m1tmc::MAXIMUM_CAMPAIGN_SETTINGS_BYTES + 1, ' ')), "Settings input must be bounded.");
}

void test_evidence(const path& directory) {
    const auto original = completed_run();
    const auto text = serialize_packet_campaign_evidence(original);

    require(text.has_value(), "The M19.3 evidence serializer must produce the reader's input format.");

    const auto loaded = parse_packet_campaign_evidence(*text);

    require(loaded && serialize_packet_campaign_evidence(*loaded) == text, "M19.3 evidence must round trip with original candidate bytes, response bytes and capture identities intact.");

    const auto file = directory / "before-evidence.json";

    require(save_packet_campaign_evidence(file, original).has_value() && load_packet_campaign_evidence(file).has_value(), "Evidence must reopen from disk.");

    auto incomplete = original;
    incomplete.cases.pop_back();
    const auto incomplete_file = directory / "incomplete-evidence.json";

    require(!save_packet_campaign_evidence(incomplete_file, incomplete) && !std::filesystem::exists(incomplete_file), "An incomplete case range must be rejected before creating an evidence file.");

    auto out_of_order = original;
    out_of_order.cases[0].responses.packets.front().sequence = *out_of_order.cases[0].send_sequence;

    require(!serialize_packet_campaign_evidence(out_of_order), "Saving evidence must reject responses that do not follow the confirmed write.");

    for (auto status :
        {PacketCampaignCaseStatus::Pending, PacketCampaignCaseStatus::Queued, PacketCampaignCaseStatus::Unconfirmed, PacketCampaignCaseStatus::Cancelled}) {
        auto partial = original;
        partial.status = status == PacketCampaignCaseStatus::Unconfirmed ? PacketCampaignStatus::Failed : PacketCampaignStatus::Stopping;
        auto& item = partial.cases[1];
        item.status = status;
        item.written_timestamp_unix_us = 0;
        item.responses = {};

        if (status == PacketCampaignCaseStatus::Pending || status == PacketCampaignCaseStatus::Cancelled) {
            item.send_sequence.reset();
        }

        const auto saved = serialize_packet_campaign_evidence(partial);
        const auto read = saved ? parse_packet_campaign_evidence(*saved) : expected<PacketCampaignSnapshot, string>(std::unexpected(saved.error()));

        require(
            read &&
            read->cases[1].status == status &&
            read->status == partial.status,
            "Saved partial runs must retain uncertainty without resuming or confirming writes."
        );
    }

    auto live = original;
    live.status = PacketCampaignStatus::Running;
    live.cases[0].responses.status = PacketCampaignWindowStatus::Open;
    live.cases[0].responses.elapsed_us = 1000;

    require(parse_packet_campaign_evidence(*serialize_packet_campaign_evidence(live)).has_value(), "A saved open window must remain an inspectable snapshot.");

    auto truncated = original;
    auto& response = truncated.cases[0].responses.packets[0];
    response.payload_size = 6000;
    response.payload_truncated = true;
    const auto read = parse_packet_campaign_evidence(*serialize_packet_campaign_evidence(truncated));

    require(
        read &&
        read->cases[0].responses.packets[0].payload_truncated &&
        read->cases[0].responses.packets[0].payload_size == 6000,
        "Truncated evidence must preserve its original size and incomplete flag."
    );
    require(save_packet_campaign_evidence(directory / "prefix-evidence.json", truncated).has_value(), "A retained prefix fixture must remain inspectable from disk.");
    require(!load_packet_campaign_evidence(directory / "missing.json"), "Missing evidence must be reported without replacing a loaded run.");
}

void test_invalid_evidence() {
    const auto original = json::parse(*serialize_packet_campaign_evidence(completed_run()));
    const vector<function<void(json&)>> corruptions{
        [](json& value) {
            value["schema_version"] = 2;
        },
        [](json& value) {
            value["schema_version"] = 1.0;
        },
        [](json& value) {
            value["causal_attribution"] = true;
        },
        [](json& value) {
            value["minecraft_acceptance_confirmed"] = true;
        },
        [](json& value) {
            value["run_id"] = -1;
        },
        [](json& value) {
            value["context"]["protocol"] = 999;
        },
        [](json& value) {
            value["context"]["direction"] = "invalid";
        },
        [](json& value) {
            value["status"] = "accepted";
        },
        [](json& value) {
            value["cases"].erase(1);
        },
        [](json& value) {
            value["cases"][0]["index"] = 2;
        },
        [](json& value) {
            value["cases"][0]["status"] = "pending";
        },
        [](json& value) {
            value["cases"][0]["send_sequence"] = nullptr;
        },
        [](json& value) {
            value["cases"][0]["candidate_payload_hex"] = "0x00";
        },
        [](json& value) {
            value["cases"][0]["responses"]["elapsed_us"] = 500001;
        },
        [](json& value) {
            value["cases"][0]["responses"]["window"] = "disabled";
        },
        [](json& value) {
            value["cases"][0]["responses"]["observed_packets"] = 0;
        },
        [](json& value) {
            value["cases"][0]["responses"]["omitted_packets"] = 1;
        },
        [](json& value) {
            value["cases"][0]["responses"]["inventory_update_packets"] = 0;
        },
        [](json& value) {
            value["cases"][0]["responses"]["session_closed_in_window"] = true;
        },
        [](json& value) {
            value["cases"][0]["responses"]["packets"][0]["after_write_us"] = 500001;
        },
        [](json& value) {
            value["cases"][0]["responses"]["packets"][0]["sequence"] = 1;
        },
        [](json& value) {
            value["cases"][0]["responses"]["packets"][0]["payload_truncated"] = true;
        },
        [](json& value) {
            value["cases"][0]["responses"]["packets"][0]["kind"] = "disconnect";
        },
        [](json& value) {
            value["cases"][0]["responses"]["packets"][0]["kind"] = "unknown";
        },
        [](json& value) {
            value["cases"][0]["responses"]["packets"][0]["context"]["direction"] = "c2s";
        },
        [](json& value) {
            value["cases"][0]["responses"]["packets"][0]["packet_name"] = "invented";
        },
        [](json& value) {
            value["unknown"] = true;
        }
    };

    for (const auto& corrupt : corruptions) {
        auto invalid = original;
        corrupt(invalid);

        require(!parse_packet_campaign_evidence(invalid.dump()), "Corrupt, inconsistent or unsupported evidence must be rejected.");
    }

    string duplicate = original.dump();
    const auto position = duplicate.find("\"schema_version\":1");
    duplicate.replace(position, string("\"schema_version\":1").size(), "\"schema_version\":1,\"schema_version\":1");

    require(!parse_packet_campaign_evidence(duplicate), "Duplicate JSON fields must be rejected.");
    require(!parse_packet_campaign_evidence(original.dump() + '\0' + "trailing bytes"), "A null byte must not hide trailing evidence data.");
    require(!parse_packet_campaign_evidence(string(20, '[') + "0" + string(20, ']')), "Deeply nested input must fail within parsing bounds.");
    require(!parse_packet_campaign_evidence(string(m1tmc::MAXIMUM_CAMPAIGN_EVIDENCE_BYTES + 1, ' ')), "Oversized evidence must be rejected before parsing.");
}

void test_maximum_retention() {
    auto bounded = completed_run();
    const auto prototype = bounded.cases[0];
    bounded.cases.clear();
    bounded.options = {1, 64, 0, 5000, 1};

    for (size_t index = 1; index <= 64; ++index) {
        auto item = prototype;
        item.index = index;
        item.send_sequence = index * 1000;
        item.responses = {};
        item.responses.status = PacketCampaignWindowStatus::Open;
        PlayPacketEvent event;
        event.original.context = {MINECRAFT_PROTOCOL_1_21_7_TO_1_21_8, ProtocolState::Play, PacketDirection::ServerToClient};
        event.original.identifier = m1tmc::test::v772::CLIENTBOUND_KEEP_ALIVE_PACKET_IDENTIFIER;
        event.original.payload = vector<byte>(6000, byte{0});

        for (size_t response = 1; response <= 40; ++response) {
            event.sequence = *item.send_sequence + response;
            record_campaign_response(item.responses, event, response);
        }

        item.responses.status = PacketCampaignWindowStatus::Completed;
        item.responses.elapsed_us = 1000;
        bounded.cases.push_back(item);
    }

    const auto text = serialize_packet_campaign_evidence(bounded);
    const auto loaded = text ? parse_packet_campaign_evidence(*text) : expected<PacketCampaignSnapshot, string>(std::unexpected(text.error()));

    require(
        loaded &&
        loaded->cases.size() == 64 &&
        loaded->cases.back().responses.omitted_packets == 8 &&
        loaded->cases.back().responses.retained_bytes == m1tmc::MAXIMUM_CAMPAIGN_RESPONSE_BYTES,
        "A full 64-case run at every retention limit must round trip within JSON and byte bounds."
    );
}

void test_comparison(const path& directory) {
    const auto before = completed_run();
    auto after = before;
    after.capture_session_id = "capture-after";
    const auto same = describe_packet_campaign_comparison(before, after);

    require(
        same.contains("Candidate bytes and context match") &&
        same.contains("Complete retained packets match") &&
        same.contains("capture-before") &&
        same.contains("capture-after"),
        "Comparison must use candidate bytes while retaining distinct file-scoped capture identities."
    );

    after.cases[0].packet->payload[1] = byte{1};
    after.cases[0].responses.packets[0].packet.payload[3] = byte{6};
    after.options.response_ms = 1000;
    after.session_closed = true;
    const auto changed = describe_packet_campaign_comparison(before, after);

    require(
        changed.contains("Candidate differs") &&
        changed.contains("Complete retained packets differ") &&
        changed.contains("Timing settings differ") &&
        changed.contains("Session closed: no -> yes"),
        "Changed inputs, payload observations, windows and closure must be explicit."
    );

    after.cases[0].responses.packets[0].payload_truncated = true;
    after.cases[0].responses.packets[0].payload_size = 6000;

    require(describe_packet_campaign_comparison(before, after).contains("complete payload comparison unavailable"), "A prefix must never be compared as a complete response payload.");

    after.cases.erase(after.cases.begin());
    after.options.first_case = 2;

    require(describe_packet_campaign_comparison(before, after).contains("Only present before"), "Different case ranges must retain missing-side evidence.");
    require(save_packet_campaign_evidence(directory / "after-evidence.json", after).has_value(), "The second comparison run must be savable independently.");
}

#ifdef M1TMC_TEST_TUI
void test_browser(const path& directory) {
    TuiCampaigns ui(directory);
    ui.open();
    ui.key('o');
    type_keys(ui, (directory / "before-evidence.json").string());
    ui.key('\r');

    require(contains_line(render_test_page(ui.render(24, 120), 120, 24), "Saved experiment 1"), "The browser must open a saved run without any session access.");

    ui.key('b');
    ui.key('o');
    type_keys(ui, (directory / "after-evidence.json").string());
    ui.key('\r');
    ui.key('c');

    require(contains_line(render_test_page(ui.render(24, 120), 120, 24), "Runs | comparison"), "Pinned and opened runs must be comparable in the TUI.");

    ui.key('c');
    ui.key('u');
    ui.key('s');

    require(contains_line(render_test_page(ui.render(24, 120), 120, 24), "read-only"), "Saved candidates must open a read-only byte inspector.");

    ui.key('u');
    ui.key('o');
    type_keys(ui, (directory / "missing.json").string());
    ui.key('\r');

    require(
        contains_line(render_test_page(ui.render(24, 120), 120, 24), "regular saved file") &&
        contains_line(render_test_page(ui.render(24, 120), 120, 24), "Saved experiment 1"),
        "Failed loads must leave the current run intact."
    );
    require(ui.input_active(), "Failed paths must stay editable for correction.");

    ui.cancel_input();

    ui.key('o');
    type_keys(ui, (directory / "prefix-evidence.json").string());
    ui.key('\r');
    ui.key('v');
    ui.key('u');

    require(contains_line(render_test_page(ui.render(24, 120), 120, 24), "Payload incomplete. Inspect its metadata and hex prefix in Details."), "Saved prefixes must not open as complete packets in the byte inspector.");

    ui.key('o');
    type_keys(ui, (directory / "settings.json").string());
    ui.key('\r');

    require(contains_line(render_test_page(ui.render(24, 120), 120, 24), "Runs | experiment settings"), "The saved-file browser must also inspect recipe and timing settings.");

    for (const auto& line : render_test_page(ui.render(22, 80), 80, 22)) {
        require(screen_width(line) < 80 && line.find('\x1b') == string::npos, "Saved-file pages must fit the minimum terminal and sanitize file content.");
    }
}

void test_operational_results(const path& directory) {
    TuiCampaigns browser(directory);
    browser.open();
    browser.key('o');
    type_keys(browser, (directory / "before-evidence.json").string());
    browser.key('\r');
    auto page = browser.render(30, 120);

    require(
        page.primary.heading == "CASE  WRITE STATE        OBSERVED" &&
        page.primary.lines[0].contains("Socket written") &&
        page.status.front().contains("recorded state: completed") &&
        contains_line(page.secondary.lines, "Minecraft acceptance"),
        "Saved runs must distinguish recorded completion and socket writes from Minecraft acceptance."
    );
    require(contains_line(page.secondary.lines, "Inventory updates: 1") && !contains_line(page.secondary.lines, "#201"), "Saved results must summarize traffic classifications without expanding the retained sequence by default.");

    browser.key('i');

    require(contains_line(browser.render(30, 120).secondary.lines, "Saved campaign 1"), "Full historical provenance must remain accessible explicitly.");

    browser.key('i');
    browser.navigate(1);

    require(browser.render(30, 120).primary.selected == 1, "Aligned campaign rows must retain individual case navigation.");

    PacketCampaignSnapshot active;
    MutationWorkspaceAccess access;
    access.generate = [&](auto, auto, const auto&) -> expected<PacketMutationBatch, string> {
        return batch();
    };
    access.campaign = [&] {
        return active;
    };
    TuiMutations preview(access, directory / "scripts");
    const auto source = batch().source;
    preview.open(7, PacketDraft{source.draft_id, source.source_sequence, source.context, source.packet, source.packet.payload});
    preview.key('g');
    preview.key('\r');
    active = completed_run();
    active.status = PacketCampaignStatus::Failed;
    active.cases[0].status = PacketCampaignCaseStatus::Unconfirmed;
    active.cases[0].error = "Write confirmation deadline expired.";
    active.cases[1].status = PacketCampaignCaseStatus::Queued;
    page = preview.render(30, 120);

    require(
        contains_line(page.status, "queued: 1 | unconfirmed: 1") &&
        page.primary.lines[0].contains("Write unconfirmed") &&
        page.primary.styles[0].back().tone == m1tmc::TuiTone::Modified,
        "Unconfirmed writes must remain separate from packets known to be queued."
    );
    require(contains_line(page.secondary.lines, "Write confirmation deadline expired."), "The selected write failure must remain inspectable.");
    require(std::ranges::none_of(page.actions, [](const auto& action) {
        return (action.key == 'r' || action.key == 'x') && action.enabled;
    }), "Run and stop controls must be unavailable without their execution callbacks.");

    for (const auto status : {
        PacketCampaignCaseStatus::Pending,
        PacketCampaignCaseStatus::Queued,
        PacketCampaignCaseStatus::Written,
        PacketCampaignCaseStatus::Skipped,
        PacketCampaignCaseStatus::Failed,
        PacketCampaignCaseStatus::Cancelled,
        PacketCampaignCaseStatus::Unconfirmed
    }) {
        active.cases[0].status = status;
        page = preview.render(30, 120);

        require(page.primary.lines.front().contains(m1tmc::tui_campaign_case_label(status)), "Every real write state must have a readable case label.");
        require(page.primary.styles.front().back().tone == m1tmc::tui_campaign_case_tone(status), "Case colors must follow the actual write state.");
    }

    for (const auto columns : {80, 120, 160}) {
        for (const auto& view : {browser.render(24, columns), preview.render(24, columns)}) {
            m1tmc::TuiPageAreas areas;
            const auto frame = screen_lines(m1tmc::render_tui_page(view, columns - 1, 24, &areas));

            require(areas.primary.visible_rows > 0 && areas.secondary.visible_rows > 0, "Operational results must retain selectable cases and details at supported widths.");

            for (const auto& line : frame) {
                require(screen_width(line) < static_cast<size_t>(columns), "Operational result layouts must fit the terminal width.");
            }
        }
    }

    preview.navigate(1);

    require(preview.render(30, 120).primary.selected == 1, "Live result refreshes must preserve independent case navigation.");
}

void test_regenerated_variants_start_unexecuted(const path& directory) {
    PacketCampaignSnapshot active;
    unsigned generations = 0;
    MutationWorkspaceAccess access;
    access.generate = [&](auto, auto, const auto&) -> expected<PacketMutationBatch, string> {
        ++generations;

        return batch();
    };
    access.campaign = [&] {
        return active;
    };
    access.run = [&](auto, auto, const auto& options) -> expected<void, string> {
        active = completed_run();
        active.run_id = 2;
        active.status = PacketCampaignStatus::Running;
        active.options = options;
        active.cases.resize(1);
        active.cases.front().status = PacketCampaignCaseStatus::Queued;
        active.cases.front().responses = {};

        return {};
    };
    TuiMutations ui(access, directory / "scripts");
    const auto source = batch().source;
    ui.open(7, PacketDraft{source.draft_id, source.source_sequence, source.context, source.packet, source.packet.payload});
    ui.key('g');
    ui.key('\r');
    active = completed_run();

    require(ui.render(30, 120).title.contains("Run 1"), "The existing run fixture must first be visible.");

    ui.key('g');
    ui.key('\r');
    const auto preview = ui.render(30, 120);

    require(
        generations == 2 &&
        preview.title.contains("Variants") &&
        contains_line(preview.status, "Preview cases:") &&
        contains_line(preview.primary.lines, "Not run") &&
        !contains_line(preview.primary.lines, "Socket written"),
        "Regenerating identical variants must not reattach an earlier run's results to a fresh preview."
    );

    ui.key('r');
    ui.key('c');
    ui.key('\r');

    require(ui.render(30, 120).title.contains("Run 2") && contains_line(ui.render(30, 120).primary.lines, "Queued"), "A newly confirmed run must display its authoritative results after regeneration.");
}

void test_settings_in_preview(const path& directory) {
    int sends = 0;
    int generations = 0;
    PacketCampaignSnapshot active;
    MutationWorkspaceAccess access;
    access.generate = [&](auto, auto, const auto&) -> expected<PacketMutationBatch, string> {
        ++generations;

        return batch();
    };
    access.run = [&](auto, auto, const auto& options) -> expected<void, string> {
        ++sends;

        require(
            options.write_timeout_ms == 7500 &&
            options.last_case == 2 &&
            options.response_ms == 500,
            "The explicit run must preserve all loaded settings."
        );

        return {};
    };
    access.campaign = [&] {
        return active;
    };
    TuiMutations ui(access, directory / "scripts");
    const auto& source = batch().source;
    ui.open(7, PacketDraft{source.draft_id, source.source_sequence, source.context, source.packet, source.packet.payload});
    ui.key('g');
    ui.key('\r');
    ui.key('l');
    type_keys(ui, (directory / "settings.json").string());
    ui.key('\r');
    ui.key('R');

    require(
        sends == 0 &&
        generations == 1 &&
        !ui.input_active(),
        "Loading settings must clear a stale preview and cannot generate or send a case."
    );

    ui.key('g');
    ui.key('\r');
    ui.key('R');

    require(contains_line(render_test_page(ui.render(24, 120), 120, 24), "1 2 250 500"), "The run dialog must offer the saved range and timing explicitly.");

    ui.key('\r');

    require(sends == 0 && contains_line(render_test_page(ui.render(24, 120), 120, 24), "Confirm experiment"), "Advanced run settings must pass through the shared final send confirmation.");

    ui.key('\r');

    require(sends == 1 && generations == 2, "Only the explicit run confirmation may start a campaign.");

    active = completed_run();
    active.status = PacketCampaignStatus::Running;
    ui.key('l');
    type_keys(ui, (directory / "settings.json").string());
    ui.key('\r');

    require(contains_line(render_test_page(ui.render(24, 120), 120, 24), "Stop the current campaign"), "Loading settings during an active run must not discard its preview or execution state.");
}
#endif

}

int main() {
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory = std::filesystem::temp_directory_path() / ("m1tmc-campaign-workspace-" + std::to_string(suffix));
    std::filesystem::create_directories(directory);

    try {
        test_settings(directory);
        test_evidence(directory);
        test_invalid_evidence();
        test_maximum_retention();
        test_comparison(directory);
#ifdef M1TMC_TEST_TUI
        test_browser(directory);
        test_operational_results(directory);
        test_regenerated_variants_start_unexecuted(directory);
        test_settings_in_preview(directory);
#endif
    } catch (...) {
        std::filesystem::remove_all(directory);
        throw;
    }

    std::filesystem::remove_all(directory);
    cout << "Packet campaign workspace tests passed.\n";
}
