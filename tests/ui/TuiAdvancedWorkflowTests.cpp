// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "control/PacketVariantArchive.hpp"
#include "ui/workspaces/TuiTestResults.hpp"
#include "ui/workspaces/TuiCaptureFiles.hpp"
#include "ui/workspaces/TuiPacketTesting.hpp"
#include "ui/workspaces/TuiScripts.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <thread>

namespace {

using m1tmc::test::contains_line;
using m1tmc::test::paste_text;

using namespace m1tmc;
using m1tmc::test::require;
using std::string;
using std::string_view;
using std::filesystem::path;

struct Directory {
    path root = test::temporary_directory("m1tmc-advanced-");

    ~Directory() {
        std::filesystem::remove_all(root);
    }
};

string read(const path& file) {
    std::ifstream input(file, std::ios::binary);

    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void script_save_run_and_file_lifecycle() {
    Directory directory;
    ProgramSnapshot run;
    unsigned starts = 0;
    unsigned stops = 0;
    string accepted_source;
    ScriptWorkspaceAccess access;
    access.directory = directory.root;
    access.snapshot = [&] { return run; };
    access.run = [&](std::uint64_t session, string_view source, const auto&) {
        ++starts;
        accepted_source = source;
        ++run.run_id;
        run.phase = ProgramPhase::Running;
        run.session = session;

        return string("Started");
    };
    access.stop = [&] {
        ++stops;
        run.phase = ProgramPhase::Stopped;

        return string("Stopped");
    };
    TuiScripts scripts(access);

    scripts.open({});
    scripts.key('n');

    const string source = "protocol 772\nshow 42\n";
    paste_text(scripts, source);

    require(contains_line(scripts.render(30, 120).status, "Valid script"), "The current buffer must show engine validation before execution.");

    scripts.key(TERMINAL_KEY_SAVE);
    paste_text(scripts, "calculation");
    scripts.key('\r');

    require(
        starts == 0 &&
        read(directory.root / "calculation.m1t") == source &&
        scripts.render(30, 120).primary.caret,
        "Save must preserve editor focus and exact source without executing."
    );

    scripts.key(7);

    require(
        starts == 1 &&
        run.session == 0 &&
        accepted_source == source,
        "Save and run must submit exactly the saved local source without a connection."
    );

    scripts.key(7);

    require(starts == 1, "A second run action must not replace an active execution.");

    scripts.key('x');
    scripts.key('e');
    paste_text(scripts, "show true\n");
    scripts.key(7);

    require(stops == 1, "Stop must cancel the active script.");
    require(starts == 2, "Save and run must start the revised script: " + scripts.render(30, 120).message);
    require(read(directory.root / "calculation.m1t") == accepted_source, "The explicit combined action must save the accepted revision before starting it.");

    run.phase = ProgramPhase::Failed;
    run.failure_source_line = 2;
    run.message = "Submitted failure";
    scripts.key('e');
    paste_text(scripts, "show 7\n");
    scripts.key(TERMINAL_KEY_FINISH);

    require(contains_line(scripts.render(30, 120).status, "buffer differs"), "Run feedback must identify when the editor differs from the accepted source.");

    scripts.key('l');

    require(scripts.render(30, 120).title.contains("unsaved"), "Reload must preserve unsaved work until it is explicitly discarded.");

    scripts.key('d');
    scripts.key('y');

    const string external = "protocol 772\nshow 99\n";
    std::ofstream(directory.root / "calculation.m1t", std::ios::binary) << external;

    require(read(directory.root / "calculation.m1t") == external, "The external fixture must preserve exact source bytes before reload.");

    scripts.key('l');

    require(scripts.copy_selection() == external && starts == 2, "Reload must update the buffer without running the externally changed file.");

    scripts.key('f');
    scripts.key('D');

    require(scripts.render(30, 120).message.empty() && scripts.render(30, 120).prompt.contains("Remove calculation.m1t"), "Removing a script must confirm its exact selected filename.");

    std::ofstream(directory.root / "calculation.m1t", std::ios::binary) << "external replacement";
    scripts.key('\r');

    require(std::filesystem::exists(directory.root / "calculation.m1t") && scripts.render(30, 120).message.contains("changed"), "Removal must not act on a file that changed after review.");

    scripts.cancel_input();
    scripts.key('D');
    scripts.key('\r');

    require(
        !std::filesystem::exists(directory.root / "calculation.m1t") &&
        scripts.render(30, 120).title.contains("unsaved") &&
        starts == 2,
        "Confirmed removal must retain the loaded buffer and cannot execute it."
    );
}

void script_readiness_and_name_editing() {
    Directory directory;
    unsigned starts = 0;
    ScriptWorkspaceAccess access;
    access.directory = directory.root;
    access.run = [&](std::uint64_t session, string_view, const auto&) {
        require(session == 7, "Network scripts must retain the selected connection.");

        ++starts;

        return string("Started");
    };
    TuiScripts scripts(access);

    scripts.open(7);
    scripts.key('n');
    paste_text(scripts, "protocol 772\nsend c2s 0x34 0000\n");
    scripts.refresh(7, SessionSnapshot{7, ProtocolState::Login, 772, false, false});
    require(contains_line(scripts.render(30, 120).status, "Requires a compatible connection"), "A login connection cannot run this script.");

    scripts.key(7);

    const auto unavailable = scripts.render(30, 120);

    require(starts == 0 && unavailable.message.contains("requires a ready connection") && !contains_line(unavailable.status, "Requires a compatible connection"), "Rejecting Run must explain the connection requirement once.");

    scripts.key(TERMINAL_KEY_SAVE);
    paste_text(scripts, "netx");
    scripts.escape("\x1b[D");
    scripts.escape("\x1b[3~");
    paste_text(scripts, "work");
    scripts.key('\r');

    require(std::filesystem::exists(directory.root / "network.m1t"), "Save-name editing must support cursor movement and Delete.");

    scripts.refresh(7, SessionSnapshot{7, ProtocolState::Play, 773, true, true});
    scripts.key(7);

    require(starts == 0, "A ready connection with a different protocol must remain ineligible.");

    scripts.refresh(7, SessionSnapshot{7, ProtocolState::Play, 772, true, true});
    require(scripts.render(30, 120).message.empty() && starts == 0, "A compatible connection must clear the rejection without resubmitting the script.");
    scripts.key(7);

    require(starts == 1, "A matching ready connection must support intentional execution.");
}

PacketDraft draft() {
    const PacketContext context{772, ProtocolState::Play, PacketDirection::ClientToServer};
    MinecraftPacket packet{0x34, {std::byte{0}, std::byte{2}}};

    return {1, 77, context, packet, packet.payload};
}

void program_review_errors_and_ownership() {
    Directory directory;
    unsigned generations = 0;
    unsigned starts = 0;
    unsigned stops = 0;
    PacketTestRunSnapshot active;
    PacketVariationWorkspaceAccess access;
    access.generate = [&](auto, auto, const auto& recipe) {
        ++generations;

        const auto source = draft();

        return generate_packet_variants({source.id, source.source_sequence, source.context, source.packet}, recipe);
    };
    access.run = [&](auto session, const auto& batch, const auto& options) -> std::expected<void, string> {
        ++starts;
        active.run_id = starts;
        active.session = session;
        active.batch_id = batch;
        active.options = options;
        active.status = PacketTestRunStatus::Running;

        return {};
    };
    access.test_run = [&] { return active; };
    access.stop = [&](auto) {
        ++stops;
        active.status = PacketTestRunStatus::Stopped;

        return string("Stopped");
    };
    TuiPacketTesting packet_testing(access, directory.root / "scripts");

    packet_testing.open(7, draft());
    packet_testing.key('g');
    packet_testing.key(TERMINAL_KEY_CLEAR);
    paste_text(packet_testing, "unknown recipe");
    packet_testing.key('\r');

    require(packet_testing.input_active() && generations == 0, "Invalid recipes must retain their editable input and cannot generate cases.");

    packet_testing.key(TERMINAL_KEY_CLEAR);
    paste_text(packet_testing, "field slotId 0,9");
    packet_testing.key('\r');

    auto page = packet_testing.render(36, 160);

    require(
        generations == 1 &&
        starts == 0 &&
        contains_line(page.secondary.lines, "slotId") &&
        contains_line(page.secondary.lines, "->"),
        "Candidate generation must remain local and present semantic differences before execution."
    );

    packet_testing.key('w');
    packet_testing.key('\r');

    TuiTestResults saved(directory.root / "campaigns");

    saved.open();

    require(starts == 0 && contains_line(saved.render(36, 160).secondary.lines, "Generated variants"), "The suggested variant archive path must be discoverable in Runs and saving cannot execute it.");

    packet_testing.key('o');

    require(packet_testing.render(36, 160).title.contains("Read-only snapshot"), "The original source must remain inspectable through the existing byte inspector.");

    packet_testing.key('u');
    packet_testing.key('R');
    packet_testing.key(TERMINAL_KEY_CLEAR);
    paste_text(packet_testing, "1 2 250 0");
    packet_testing.key('\r');

    require(starts == 0 && packet_testing.render(36, 160).primary.title.contains("Confirm test run"), "Advanced options must prepare the common confirmation without sending.");

    packet_testing.key('\r');

    require(starts == 1, "Only confirming the reviewed run may start execution.");

    packet_testing.close();

    require(stops == 1, "Closing an owned active experiment must cancel future work.");

    active.status = PacketTestRunStatus::Running;
    active.batch_id = "another-investigation";
    packet_testing.open(7, draft());
    packet_testing.key('g');
    packet_testing.key(TERMINAL_KEY_CLEAR);
    paste_text(packet_testing, "field slotId 0,9");
    packet_testing.key('\r');

    const auto preset = directory.root / "other-field.json";
    const PacketTestRunSettings settings{*parse_packet_variation_settings("field unavailable 0"), {}};

    require(save_packet_test_run_settings(preset, settings).has_value(), "A preset can be valid independently of the selected packet context.");

    packet_testing.key('l');
    paste_text(packet_testing, preset.string());
    packet_testing.key('\r');

    require(packet_testing.input_active() && packet_testing.render(36, 160).message.contains("This packet lacks the saved field"), "An incompatible preset must retain the preview and input rather than silently substitute another field.");

    packet_testing.cancel_input();
    packet_testing.close();

    require(stops == 1, "Closing a local preview must not stop an unrelated experiment on the same connection.");
}

void saved_variant_investigations() {
    Directory directory;
    const auto source = draft();
    const auto recipe = parse_packet_variation_settings("field slotId 0,9");

    require(recipe.has_value(), "The saved variant fixture must have a valid recipe.");

    const auto variants = generate_packet_variants({source.id, source.source_sequence, source.context, source.packet}, *recipe);

    require(variants.has_value(), "The fixture must produce typed candidates and a rejected value.");

    const auto file = directory.root / "variants.json";

    require(save_packet_variants(file, *variants).has_value(), "The existing variant archive format must be saved unchanged.");

    const auto loaded = load_packet_investigation(file);

    require(loaded && std::holds_alternative<PacketVariantBatch>(*loaded), "Saved investigations must dispatch through existing variant validation.");

    TuiTestResults runs(directory.root);

    runs.open();

    require(contains_line(runs.render(36, 160).secondary.lines, "Generated variants"), "Selecting a saved file must preview its validated meaning without opening or running it.");

    runs.key('\r');

    require(runs.render(36, 160).title.contains("saved variants") && runs.copy_selection().contains(variants->id), "Saved candidates must open read-only with their exact identity available for Copy.");

    runs.key('u');

    require(runs.render(36, 160).title.contains("Read-only snapshot"), "Saved candidate bytes must use the existing read-only inspector.");
    require(runs.go_back(), "Back must close the candidate inspector before leaving its investigation.");

    std::ofstream(directory.root / "broken.json") << "not json";
    runs.key('o');
    paste_text(runs, (directory.root / "broken.json").string());
    runs.key('\r');

    require(runs.input_active() && runs.render(36, 160).title.contains("saved variants"), "A malformed saved file must retain the current investigation and correction prompt.");

    runs.cancel_input();

    require(runs.go_back(), "Back must return from saved candidates to the file list.");

    runs.key('/');
    paste_text(runs, "no-such-investigation");
    runs.key('\r');

    require(contains_line(runs.render(36, 160).primary.lines, "No filenames match"), "An empty file filter must remain distinguishable from an empty directory.");
    require(!load_packet_investigation(directory.root), "Saved-file opening must reject directories before reading.");
}

void capture_file_selection() {
    Directory directory;
    const auto file = directory.root / "empty é capture.jsonl";
    std::ofstream(file).close();

    TuiCaptureFiles captures;
    captures.open(file);

    auto frame = captures.render(100, 30);

    require(contains_line(test::screen_lines(frame), "empty é capture.jsonl") && !captures.busy(), "Choosing a suggested capture must list it without starting indexing.");

    captures.escape(test::mouse_at(frame, "[folder] ..", 0));
    frame = captures.render(100, 30);
    captures.escape(test::mouse_at(frame, "empty é capture.jsonl", 0));
    frame = captures.render(100, 30);
    captures.escape(test::mouse_at(frame, "Enter Open selected", 0));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

    while (captures.busy() && std::chrono::steady_clock::now() < deadline) {
        captures.refresh();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(!captures.busy() && contains_line(test::screen_lines(captures.render(100, 30)), "This capture file is empty"), "Enter must open the selected file asynchronously without any live connection.");
}

void test_result_directory_states() {
    Directory directory;
    const auto folder = directory.root / "results";
    TuiTestResults runs(folder);
    runs.open();
    const auto missing = runs.render(24, 80);
    require(contains_line(missing.primary.lines, "does not exist") && !contains_line(missing.primary.lines, "No saved results"), "A missing folder cannot be reported as empty.");

    std::filesystem::create_directory(folder);
    runs.key('l');
    const auto empty = runs.render(24, 80);
    require(contains_line(empty.primary.lines, "No saved results") && empty.message.empty(), "Refreshing an accessible empty folder must clear its previous error.");

    const auto file = folder / "file";
    std::ofstream(file).close();
    TuiTestResults invalid(file);
    invalid.open();
    require(contains_line(invalid.render(24, 80).primary.lines, "Cannot read"), "A regular file must not masquerade as an empty results directory.");
}

void saved_history_retention_and_missing_payload() {
    Directory directory;
    const auto now = std::filesystem::file_time_type::clock::now();

    for (unsigned index = 0; index < 129; ++index) {
        const auto file = directory.root / ("old-" + std::to_string(index) + ".json");
        std::ofstream(file) << "{}";
        std::filesystem::last_write_time(file, now - std::chrono::hours(1));
    }

    PacketTestRunSnapshot run;
    run.run_id = 8;
    run.session = 7;
    run.batch_id = "missing-payload";
    run.context = draft().context;
    run.status = PacketTestRunStatus::Stopped;
    run.cases.push_back({1, PacketTestRunCaseStatus::Skipped, {}, {}});

    const auto file = directory.root / "campaign-opaque-id-evidence.json";

    require(save_packet_test_run_evidence(file, run).has_value(), "An old result may legitimately have no candidate payload.");

    std::filesystem::last_write_time(file, now);

    TuiTestResults runs(directory.root);

    runs.open();

    auto page = runs.render(30, 120);

    require(
        page.primary.lines.size() == 128 &&
        page.primary.lines.front().starts_with("Test results | ") &&
        contains_line(page.secondary.lines, "Variant payload unavailable"),
        "A bounded history must retain the newest result, label generated files, and report missing payload honestly."
    );

    runs.key('i');
    page = runs.render(30, 120);

    require(page.primary.lines.front() == file.filename().string() && contains_line(page.secondary.lines, file.string()), "Technical details must preserve exact filenames after friendly labeling.");

    runs.key('\r');
    runs.key('u');

    require(!runs.inspecting_bytes(), "A historical case without payload cannot open a fabricated packet.");
}

}

int main() {
    return m1tmc::test::run([&] {
        script_save_run_and_file_lifecycle();
        script_readiness_and_name_editing();
        program_review_errors_and_ownership();
        saved_variant_investigations();
        capture_file_selection();
        test_result_directory_states();
        saved_history_retention_and_missing_payload();
        return 0;
    });
}
