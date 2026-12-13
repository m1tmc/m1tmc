// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTestSupport.hpp"
#include "control/PacketMutationArchive.hpp"
#include "ui/workspaces/TuiCampaigns.hpp"
#include "ui/workspaces/TuiCaptureFiles.hpp"
#include "ui/workspaces/TuiMutations.hpp"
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
    ExperimentSnapshot run;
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
        run.phase = ExperimentPhase::Running;
        run.session = session;

        return string("Started");
    };
    access.stop = [&] {
        ++stops;
        run.phase = ExperimentPhase::Stopped;

        return string("Stopped");
    };
    TuiScripts scripts(access);

    scripts.open({});
    scripts.key('n');

    const string source = "protocol 772\nshow-any number 42\n";
    paste_text(scripts, source);

    require(contains_line(scripts.render(30, 120).status, "Syntax: valid"), "The current buffer must show engine validation before execution.");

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
    paste_text(scripts, "show-any boolean true\n");
    scripts.key(7);

    require(stops == 1, "Stop must cancel the active script.");
    require(starts == 2, "Save and run must start the revised script: " + scripts.render(30, 120).message);
    require(read(directory.root / "calculation.m1t") == accepted_source, "The explicit combined action must save the accepted revision before starting it.");

    run.phase = ExperimentPhase::Failed;
    run.failure_source_line = 2;
    run.message = "Submitted failure";
    scripts.key('e');
    paste_text(scripts, "show-any number 7\n");
    scripts.key(TERMINAL_KEY_FINISH);

    require(contains_line(scripts.render(30, 120).status, "buffer differs"), "Run feedback must identify when the editor differs from the accepted source.");

    scripts.key('l');

    require(scripts.render(30, 120).title.contains("unsaved"), "Reload must preserve unsaved work until it is explicitly discarded.");

    scripts.key('d');
    scripts.key('y');

    const string external = "protocol 772\nshow-any number 99\n";
    std::ofstream(directory.root / "calculation.m1t", std::ios::binary) << external;

    require(read(directory.root / "calculation.m1t") == external, "The external fixture must preserve exact source bytes before reload.");

    scripts.key('l');

    require(scripts.copy_selection() == external && starts == 2, "Reload must update the buffer without running the externally changed file.");

    scripts.key('f');
    scripts.key('D');

    require(scripts.render(30, 120).prompt.contains("Remove calculation.m1t"), "Removing a script must confirm its exact selected filename.");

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
    scripts.key(7);

    const auto unavailable = scripts.render(30, 120);

    require(starts == 0 && contains_line(unavailable.status, "execution unavailable"), "Login connections must not appear ready for a network run: " + unavailable.status.front() + " | " + unavailable.message);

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
    scripts.key(7);

    require(starts == 1, "A matching ready connection must support intentional execution.");
}

PacketDraft draft() {
    const PacketContext context{772, ProtocolState::Play, PacketDirection::ClientToServer};
    MinecraftPacket packet{0x34, {std::byte{0}, std::byte{2}}};

    return {1, 77, context, packet, packet.payload};
}

void experiment_review_errors_and_ownership() {
    Directory directory;
    unsigned generations = 0;
    unsigned starts = 0;
    unsigned stops = 0;
    PacketCampaignSnapshot active;
    MutationWorkspaceAccess access;
    access.generate = [&](auto, auto, const auto& recipe) {
        ++generations;

        const auto source = draft();

        return generate_packet_mutations({source.id, source.source_sequence, source.context, source.packet}, recipe);
    };
    access.run = [&](auto session, const auto& batch, const auto& options) -> std::expected<void, string> {
        ++starts;
        active.run_id = starts;
        active.session = session;
        active.batch_id = batch;
        active.options = options;
        active.status = PacketCampaignStatus::Running;

        return {};
    };
    access.campaign = [&] { return active; };
    access.stop = [&](auto) {
        ++stops;
        active.status = PacketCampaignStatus::Stopped;

        return string("Stopped");
    };
    TuiMutations experiments(access, directory.root / "scripts");

    experiments.open(7, draft());
    experiments.key('g');
    experiments.key(TERMINAL_KEY_CLEAR);
    paste_text(experiments, "unknown recipe");
    experiments.key('\r');

    require(experiments.input_active() && generations == 0, "Invalid recipes must retain their editable input and cannot generate cases.");

    experiments.key(TERMINAL_KEY_CLEAR);
    paste_text(experiments, "field slotId 0,9");
    experiments.key('\r');

    auto page = experiments.render(36, 160);

    require(
        generations == 1 &&
        starts == 0 &&
        contains_line(page.secondary.lines, "slotId") &&
        contains_line(page.secondary.lines, "->"),
        "Candidate generation must remain local and present semantic differences before execution."
    );

    experiments.key('w');
    experiments.key('\r');

    TuiCampaigns saved(directory.root / "campaigns");

    saved.open();

    require(starts == 0 && contains_line(saved.render(36, 160).secondary.lines, "Generated variants"), "The suggested variant archive path must be discoverable in Runs and saving cannot execute it.");

    experiments.key('o');

    require(experiments.render(36, 160).title.contains("Read-only snapshot"), "The original source must remain inspectable through the existing byte inspector.");

    experiments.key('u');
    experiments.key('R');
    experiments.key(TERMINAL_KEY_CLEAR);
    paste_text(experiments, "1 2 250 0");
    experiments.key('\r');

    require(starts == 0 && experiments.render(36, 160).primary.title.contains("Confirm experiment"), "Advanced options must prepare the common confirmation without sending.");

    experiments.key('\r');

    require(starts == 1, "Only confirming the reviewed run may start execution.");

    experiments.close();

    require(stops == 1, "Closing an owned active experiment must cancel future work.");

    active.status = PacketCampaignStatus::Running;
    active.batch_id = "another-investigation";
    experiments.open(7, draft());
    experiments.key('g');
    experiments.key(TERMINAL_KEY_CLEAR);
    paste_text(experiments, "field slotId 0,9");
    experiments.key('\r');

    const auto preset = directory.root / "other-field.json";
    const PacketCampaignSettings settings{*parse_packet_mutation_recipe("field unavailable 0"), {}};

    require(save_packet_campaign_settings(preset, settings).has_value(), "A preset can be valid independently of the selected packet context.");

    experiments.key('l');
    paste_text(experiments, preset.string());
    experiments.key('\r');

    require(experiments.input_active() && experiments.render(36, 160).message.contains("Saved field is unavailable"), "An incompatible preset must retain the preview and input rather than silently substitute another field.");

    experiments.cancel_input();
    experiments.close();

    require(stops == 1, "Closing a local preview must not stop an unrelated experiment on the same connection.");
}

void saved_variant_investigations() {
    Directory directory;
    const auto source = draft();
    const auto recipe = parse_packet_mutation_recipe("field slotId 0,9");

    require(recipe.has_value(), "The saved variant fixture must have a valid recipe.");

    const auto variants = generate_packet_mutations({source.id, source.source_sequence, source.context, source.packet}, *recipe);

    require(variants.has_value(), "The fixture must produce typed candidates and a rejected value.");

    const auto file = directory.root / "variants.json";

    require(save_packet_mutations(file, *variants).has_value(), "The existing variant archive format must be saved unchanged.");

    const auto loaded = load_packet_investigation(file);

    require(loaded && std::holds_alternative<PacketMutationBatch>(*loaded), "Saved investigations must dispatch through existing variant validation.");

    TuiCampaigns runs(directory.root);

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

void saved_history_retention_and_missing_payload() {
    Directory directory;
    const auto now = std::filesystem::file_time_type::clock::now();

    for (unsigned index = 0; index < 129; ++index) {
        const auto file = directory.root / ("old-" + std::to_string(index) + ".json");
        std::ofstream(file) << "{}";
        std::filesystem::last_write_time(file, now - std::chrono::hours(1));
    }

    PacketCampaignSnapshot run;
    run.run_id = 8;
    run.session = 7;
    run.batch_id = "missing-payload";
    run.context = draft().context;
    run.status = PacketCampaignStatus::Stopped;
    run.cases.push_back({1, PacketCampaignCaseStatus::Skipped, {}, {}});

    const auto file = directory.root / "campaign-opaque-id-evidence.json";

    require(save_packet_campaign_evidence(file, run).has_value(), "An old result may legitimately have no candidate payload.");

    std::filesystem::last_write_time(file, now);

    TuiCampaigns runs(directory.root);

    runs.open();

    auto page = runs.render(30, 120);

    require(
        page.primary.lines.size() == 128 &&
        page.primary.lines.front().starts_with("Experiment results | ") &&
        contains_line(page.secondary.lines, "Candidate payload unavailable"),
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
        experiment_review_errors_and_ownership();
        saved_variant_investigations();
        capture_file_selection();
        saved_history_retention_and_missing_payload();
        return 0;
    });
}
