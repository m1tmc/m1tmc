// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "ui/TuiTests.hpp"
#include "ui/TuiTestSupport.hpp"
#include "ui/workspaces/TuiScripts.hpp"

#include <fstream>
#include <iterator>

namespace m1tmc::test::tui {

using m1tmc::test::contains_line;
using m1tmc::test::render_test_page;

using std::string;
using std::string_view;
using std::vector;

void test_script_editing_and_run_feedback() {
    const auto directory = m1tmc::test::temporary_directory("m1tmc-script-edit-");
    m1tmc::ProgramSnapshot run;
    m1tmc::ScriptWorkspaceAccess access;
    access.directory = directory;
    access.snapshot = [&] {
        return run;
    };
    const string details = string(120, 'a') + " HTTP acknowledged=1";
    access.status = [&] { return details; };
    string submitted;
    access.run = [&](auto, std::string_view source, const auto&) {
        submitted = source;
        ++run.run_id;
        run.phase = m1tmc::ProgramPhase::Running;

        return string("Submitted");
    };
    m1tmc::TuiScripts scripts(access);

    scripts.open(7);
    scripts.key('n');

    m1tmc::test::paste_text(scripts, string("protocol 772\n  wait 1"));

    scripts.key('\r');

    m1tmc::test::paste_text(scripts, string("wait 2"));
    m1tmc::test::paste_text(scripts, string("\nshow 1"));

    const string expected = "protocol 772\n  wait 1\n  wait 2\nshow 1";
    scripts.key(19);

    m1tmc::test::paste_text(scripts, string("indented"));

    scripts.key('\r');

    const auto file = directory / "indented.m1t";
    auto read = [&](const auto& path) {
        std::ifstream input(path);

        return string(std::istreambuf_iterator<char>(input), {});
    };
    require(read(file) == expected && scripts.render(24, 120).primary.caret, "Saving must retain editor focus and exact typed/pasted indentation.");

    scripts.key(5);
    scripts.key('r');

    require(submitted == expected && contains_line(scripts.render(24, 120).status, "Running"), "Run must submit the exact saved buffer and expose engine state.");

    run.phase = m1tmc::ProgramPhase::AwaitingPacket;

    require(contains_line(scripts.render(24, 120).status, "Waiting for packet"), "Packet waits must remain distinct from execution.");

    run.phase = m1tmc::ProgramPhase::AwaitingReplacement;

    require(contains_line(scripts.render(24, 120).status, "Interception enabled"), "Replacement arming must use the actual runner phase.");

    run.phase = m1tmc::ProgramPhase::Completed;
    run.queued = 1;

    require(contains_line(scripts.render(24, 120).status, "acceptance unknown"), "Completed steps must not imply socket writes or Minecraft acceptance.");

    run.storage_open = true;
    const auto previous = run.run_id;
    scripts.key('r');
    require(run.run_id == previous && contains_line(scripts.render(24, 120).status, "Completing pending outputs"), "Pending outputs must remain visible and prevent a new submission.");
    require(scripts.render(24, 80).message.contains("Run blocked"), "A blocked submission needs distinct feedback.");
    run.storage_open = false;
    run.datasets.accepted = 3;
    run.datasets.committed = 2;
    run.deliveries.accepted = 1;

    const auto pending = scripts.render(24, 80);
    require(contains_line(pending.status, "Rows | committed 2 | pending 1"), "A queued row must remain distinct from a commit.");
    require(contains_line(pending.status, "HTTP | acknowledged 0 | pending 1"), "A pending request must fit the compact view.");

    run.datasets.committed = 3;
    run.deliveries.succeeded = 1;
    require(scripts.render(24, 80).message.empty(), "A settled run must clear the blocked submission warning.");
    require(contains_line(scripts.render(24, 80).status, "HTTP | acknowledged 1 | pending 0"), "Completion must update the visible HTTP outcome.");

    scripts.key('t');
    const auto trace = scripts.render(24, 80);
    require(contains_line(trace.primary.lines, "HTTP acknowledged=1"), "A long trace entry must wrap at the terminal width.");
    require(scripts.copy_selection() == details + '\n', "Copying the trace must preserve the original line breaks.");
    scripts.key('t');

    run.phase = m1tmc::ProgramPhase::Failed;
    run.failure_source_line = 2;
    run.message = "helpers.m1t:8: test error";

    for (const size_t width : {80, 120, 160}) {
        const auto page = scripts.render(40, width);

        require(page.secondary.title == "Run #1 error" && !contains_line(page.status, "helpers.m1t"), "The error panel must identify the run without duplicating its diagnostic.");
        require(contains_line(page.secondary.lines, "helpers.m1t:8"), "Detailed runtime errors must remain visible outside the trace log.");
    }

    scripts.key('e');
    scripts.paste(' ');
    scripts.key(18);

    require(scripts.render(24, 120).prompt.contains("Discard"), "Restore must confirm before discarding modifications.");

    scripts.cancel_input();

    require(scripts.render(24, 120).primary.caret.has_value(), "Cancelling restore must keep editor focus and content.");

    scripts.key(18);
    scripts.key('y');
    scripts.key(5);
    std::ofstream(file) << "external update";
    scripts.key('s');
    scripts.key('\r');

    require(read(file) == "external update" && scripts.render(24, 120).message.contains("changed externally"), "Save must not overwrite externally modified content.");

    scripts.key(21);

    m1tmc::test::paste_text(scripts, string("copy"));

    scripts.key('\r');

    require(read(directory / "copy.m1t") == expected, "Save under a new name must preserve the reviewed buffer after a conflict.");

    scripts.key('n');

    for (unsigned line = 0; line < 20; ++line) {
        m1tmc::test::paste_text(scripts, string("# row\n"));
    }
    require(scripts.place_cursor(0, 0), "A new editor must accept cursor positioning.");

    scripts.escape("\x1b[6~");

    require(scripts.render(24, 80).primary.title.contains("line 11, column 1"), "Page Down must move through the editable buffer.");

    scripts.escape("\x1b[5~");

    require(scripts.render(24, 80).primary.title.contains("line 1, column 1"), "Page Up must preserve the editing column.");

    std::filesystem::remove_all(directory);
}

void test_script_workspace() {
    {
        const auto directory = m1tmc::test::temporary_directory("m1tmc-script-minecraft-");
        const string source = R"(protocol any
minecraft action_bar {text: "Ready"}
minecraft play_sound {sound: "block.note_block.harp"}
minecraft particles {particle: "note"}
wait 10000
)";
        std::ofstream(directory / "display.m1t", std::ios::binary) << source;
        boost::asio::io_context context;
        SessionSnapshot target{7, ProtocolState::Play, 47, true, true};
        target.identity = "selected";
        vector<string> operations;
        ProgramRunner runner(context, {}, {}, {}, {}, [&](auto) { return std::optional(target); }, {}, {}, {}, {},
            [&](const SessionSnapshot& session, const InterfaceRequest& command) -> std::expected<InterfaceReceipt, string> {
                require(session.number == 7 && session.identity == target.identity, "Bind portable interface source to the selected client.");
                operations.push_back(command.operation);
                return InterfaceReceipt{};
            });

        ScriptWorkspaceAccess access;
        access.directory = directory;
        access.snapshot = [&] { return runner.snapshot(); };
        access.run = [&](auto session, string_view program, const ProgramInputs& inputs) {
            require(program == source, "Preserve portable Minecraft source.");
            return runner.run(session, 47, program, nullptr, {}, inputs);
        };
        TuiScripts scripts(access);
        scripts.open(7);
        scripts.key('\r');
        require(!runner.snapshot().run_id, "Opening the interface program must be passive.");
        scripts.key('r');
        context.poll();
        require(operations == vector<string>{"action_bar", "play_sound", "particles"}, "Run the native interface command from Scripts.");
        runner.stop();
        require(operations == vector<string>{"action_bar", "play_sound", "particles", ""}, "Retire the TUI display on cancellation.");
        std::filesystem::remove_all(directory);
    }

    {
        const auto directory = m1tmc::test::temporary_directory("m1tmc-shared-");
        const string source = "let title = \"星\"\r\nshow title\r\n";
        const auto file = directory / u8"Résumé 世界.m1t";
        std::ofstream(file, std::ios::binary) << source;

        ScriptWorkspaceAccess access;
        access.directory = directory;
        string submitted;
        access.run = [&](auto, string_view program, const auto&) {
            submitted = program;
            return string("Submitted");
        };

        TuiScripts scripts(access);
        scripts.open({});
        require(contains_line(scripts.render(24, 120).primary.lines, "Résumé 世界.m1t"), "List shared scripts with spaces and Unicode names.");
        scripts.key('\r');
        require(submitted.empty(), "Opening a shared script must stay passive.");
        scripts.key('r');
        require(submitted == source, "Run the exact shared UTF-8 bytes including CRLF.");

        scripts.key('s');
        scripts.key(21);
        m1tmc::test::paste_text(scripts, string("../outside"));
        scripts.key('\r');
        require(scripts.input_active(), "Reject path components in a script name.");
        scripts.key(21);
        m1tmc::test::paste_text(scripts, string("Copie 世界"));
        scripts.key('\r');
        require(std::filesystem::is_regular_file(directory / u8"Copie 世界.m1t"), "Save the renamed script in the same directory.");
        std::filesystem::remove_all(directory);
    }

    {
        const auto directory = m1tmc::test::temporary_directory("m1tmc-script-events-");
        boost::asio::io_context context;
        vector<string> messages;
        ProgramAccess permissions;
        permissions.datasets["samples"] = directory / "samples.sqlite";

        ProgramRunner runner(context, {}, {});
        ScriptWorkspaceAccess access;
        access.directory = directory;
        access.snapshot = [&] { return runner.snapshot(); };
        access.run = [&](auto session, string_view source, const ProgramInputs& values) {
            return runner.run(session, 772, source, nullptr, {}, values, permissions);
        };
        access.stop = [&] { return runner.stop(); };
        access.status = [&] { return runner.status(); };

        TuiScripts scripts(access);
        scripts.open({});
        scripts.key('n');
        const string program = "protocol 772\ninput initial number\nstate count: number = initial\nevery 5ms as a_tick policy queue limit 1\n    count = count + 1\n    show count as number\nend\n";

        for (char ch : program) {
            if (ch == '\n') {
                scripts.paste('\r');
            }

            scripts.paste(ch);
        }

        require(scripts.copy_selection() == program, "Windows paste must preserve each newline and the original indentation exactly once.");
        require(!runner.snapshot().run_id, "Pasting generated source cannot enable a listener.");
        scripts.key(7);
        scripts.paste('t');
        scripts.key('\r');
        require(scripts.input_active() && !runner.snapshot().run_id, "Save and run waits for declared inputs.");

        m1tmc::test::paste_text(scripts, string("{\"initial\":1\n2}"));
        scripts.key('\r');
        require(scripts.input_active() && !runner.snapshot().run_id, "A line break cannot join two JSON numbers into a different input.");

        scripts.key(21);
        m1tmc::test::paste_text(scripts, string("{\r\n    \"initial\": 7\r\n}"));

        scripts.key('\r');
        context.run_for(std::chrono::milliseconds(200));
        const auto result = runner.snapshot();
        require(result.phase == ProgramPhase::Completed && result.shown_values->at(6)->value == 8,
            "The TUI must run the saved program with the supplied JSON inputs.");

        scripts.key('n');
        const string exported = "state count: number = 1\nevery 20ms as a_tick policy queue limit 2\n    count = count + 1\n    show count as number\nend\n";
        m1tmc::test::paste_text(scripts, exported);
        scripts.key(19);
        scripts.paste('v');
        scripts.key('\r');
        scripts.paste(0xc3);
        scripts.key(7);

        require(runner.snapshot().run_id == result.run_id, "An incomplete pasted UTF-8 character must block execution even when the visible prefix matches the saved file.");

        scripts.key(18);
        scripts.key(5);
        scripts.key('f');
        scripts.key('\r');
        require(scripts.copy_selection() == exported && runner.snapshot().run_id == result.run_id, "Opening the saved export must retain its source without running it.");

        scripts.key('r');
        context.restart();
        context.run_for(std::chrono::milliseconds(400));

        const auto visual = runner.snapshot();
        require(
            visual.run_id != result.run_id &&
            visual.phase == ProgramPhase::Completed &&
            visual.shown_values->at(4)->value == 3,
            "The TUI must run the complete exported timer counter unchanged."
        );

        scripts.key('n');
        const string functions = R"(input amount number

function magnitude(sample: number) -> number
    return abs(sample)
end

function delayedSize(n: number) -> number
    wait 1
    let result_call1 = magnitude(n)
    return result_call1
end

let result_call2 = delayedSize(amount)
let result_call3 = delayedSize(-22)
show result_call2 + result_call3 as number
)";
        m1tmc::test::paste_text(scripts, functions);
        require(scripts.copy_selection() == functions && runner.snapshot().run_id == visual.run_id, "Opening native functions must preserve their source without evaluating them.");

        scripts.key(7);
        scripts.paste('m');
        scripts.key('\r');
        require(scripts.input_active(), "The local program requires its declared input.");

        m1tmc::test::paste_text(scripts, string(R"({"amount":-20})"));
        scripts.key('\r');
        context.restart();
        context.run_for(std::chrono::milliseconds(400));

        const auto calculated = runner.snapshot();
        require(
            calculated.phase == ProgramPhase::Completed &&
            calculated.shown_values &&
            calculated.shown_values->at(15)->value == 42,
            "Both native calls must resume once and display their combined result."
        );

        scripts.key('n');
        const string report = R"(function printAmount(amount: number)
    if amount < 0
        return
    end
    wait 1
    show amount
end

call printAmount(9007199254740993)
call printAmount(-1)
)";
        m1tmc::test::paste_text(scripts, report);
        require(scripts.copy_selection() == report && runner.snapshot().run_id == calculated.run_id, "Pasting calls must keep the previous run unchanged.");

        scripts.key(7);
        scripts.paste('p');
        scripts.key('\r');
        context.restart();
        context.run_for(std::chrono::milliseconds(400));

        const auto printed = runner.snapshot();
        require(
            printed.phase == ProgramPhase::Completed &&
            printed.shown_values &&
            printed.shown_values->size() == 1 &&
            printed.shown_values->at(6)->value == 9007199254740993ULL,
            "The exported calls must preserve the exact integer and skip the negative value."
        );

        scripts.key('n');
        m1tmc::test::paste_text(scripts, string("dataset samples table \"stats\" (\"count\": integer)\ninsert samples {count: 7}\n"));
        require(!std::filesystem::exists(directory / "samples.sqlite"), "Editing an insert cannot create the database.");

        scripts.key(7);
        scripts.paste('d');
        scripts.key('\r');
        context.restart();
        context.run_for(std::chrono::milliseconds(500));

        const auto stored = runner.snapshot();
        require(stored.phase == ProgramPhase::Completed && stored.datasets.committed == 1, "Save and run must commit the authorized row.");

        const string timer = R"(dataset samples table "totals" ("total": integer)
every 20ms as a_tick policy queue limit 1
    insert samples {"total": 21 * 2}
    webhook "aaaaaaaa-1111-2222-3333-444444444444" http put({}, "total", 21 * 2)
end
)";
        scripts.key('n');
        m1tmc::test::paste_text(scripts, timer);
        scripts.key(19);
        scripts.paste('h');
        scripts.key('\r');
        scripts.key(5);
        require(scripts.copy_selection() == timer && runner.snapshot().run_id == stored.run_id, "Saving the timer must preserve its source without executing it.");

        const auto totals = directory / "totals.sqlite";
        permissions.datasets["samples"] = totals;
        scripts.key('r');
        require(!std::filesystem::exists(totals) && runner.snapshot().run_id == stored.run_id, "A database grant alone cannot start the timer or open storage.");

        permissions.delivery = std::make_shared<DeliveryQueue>();
        permissions.destinations["aaaaaaaa-1111-2222-3333-444444444444"] = {WebhookKind::Http, 1000, false, [&](const auto& body, const auto&, const auto&) {
            messages.push_back(body);
            return WebhookResponse{204};
        }};

        scripts.key('r');
        require(runner.snapshot().active(), runner.status());
        context.restart();
        context.run_for(std::chrono::seconds(3));
        runner.wait_for_outputs();

        const auto delivered = runner.snapshot();
        require(
            delivered.phase == ProgramPhase::Completed &&
            delivered.datasets.committed == 1 &&
            delivered.deliveries.succeeded == 1 &&
            !delivered.outputs_pending() &&
            std::filesystem::exists(totals) &&
            messages == vector<string>{R"({"total":42})"},
            "The authorized timer must commit one row and deliver the same total once."
        );

        std::filesystem::remove_all(directory);
    }

    const auto directory = std::filesystem::temp_directory_path() / ("m1tmc-script-ui-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory);

    unsigned runs = 0;
    unsigned checks = 0;
    unsigned stops = 0;
    std::string executed;
    m1tmc::ScriptWorkspaceAccess access;
    access.directory = directory;
    access.check = [&](std::string_view source) {
        ++checks;

        return source.empty() ? "Empty" : "Valid";
    };
    access.run = [&](auto session, std::string_view source, const auto&) {
        const auto parsed = m1tmc::parse_program(source);

        require(session == (parsed && !m1tmc::program_requires_session(*parsed) ? 0 : 7), "TUI network runs must retain the selected connection; local calculations must use no session.");

        ++runs;
        executed = source;

        return "Started";
    };
    access.stop = [&] {
        ++stops;

        return "Stopped";
    };
    access.status = [] {
        return "idle";
    };
    access.trace = [] {
        return std::vector<std::string>{"Script line 1: test trace"};
    };
    {
        m1tmc::TuiScripts scripts(access);

        scripts.open(7);
        scripts.key('n');

        for (const auto value : std::string("send c2s 0x34 0000\n")) {
            scripts.paste(value);
        }

        scripts.key(5);
        scripts.key('v');

        require(checks == 1 && runs == 0, "Validation must not run scripts.");

        scripts.key('r');

        require(runs == 0, "Unsaved scripts must not run.");

        scripts.key(19);

        for (const auto value : std::string("example")) {
            scripts.paste(value);
        }

        scripts.key('\r');

        require(std::filesystem::is_regular_file(directory / "example.m1t"), "Save must persist the script.");

        scripts.key('r');

        require(runs == 1 && executed == "send c2s 0x34 0000\n", "Run must use exactly the visible saved buffer.");

        scripts.key('e');
        scripts.escape("\x1b[H");
        scripts.paste(' ');
        scripts.close();

        require(stops == 0, "Leaving scripts must not stop an active run.");

        scripts.open(7);
        scripts.key('r');

        require(runs == 1, "Dirty state must survive leaving the workspace.");

        scripts.key('d');
        scripts.key('y');
        scripts.key('r');

        require(runs == 2, "Discard must restore the saved buffer.");

        scripts.key('x');

        require(stops == 1, "Stop must call the runner explicitly.");

        scripts.key('t');

        const auto screen = render_test_page(scripts.render(24, 120), 120, 24);

        require(std::any_of(screen.begin(), screen.end(), [](const auto& line) { return line.find("test trace") != std::string::npos; }), "Trace view must show execution messages.");
    }
    {
        m1tmc::TuiScripts reopened(access);

        reopened.open(7);
        reopened.key('\r');
        reopened.key('r');

        require(runs == 3, "Saved scripts must reload in a new workspace.");

        std::ofstream external(directory / "example.m1t");
        external << "invalid externally changed file";
        external.close();
        reopened.key('r');

        require(runs == 4 && executed == "send c2s 0x34 0000\n", "External edits must not silently change the visible run snapshot.");

        reopened.key('s');
        reopened.key(21);

        for (const auto value : std::string("../escape")) {
            reopened.paste(value);
        }

        reopened.key('\r');

        const auto screen = render_test_page(reopened.render(24, 120), 120, 24);

        require(contains_line(screen, "Use up to 64 UTF-8 bytes"), "Save must reject path traversal.");

        reopened.close();
        reopened.open(std::nullopt);
        reopened.key('r');

        require(runs == 4, "Network scripts still require an active connection.");
    }
    {
        m1tmc::TuiScripts scripts(access);

        scripts.open(std::nullopt);
        scripts.key('n');

        for (const auto value : std::string("protocol 769\nshow 42\n")) {
            scripts.paste(value);
        }

        scripts.key(5);
        scripts.key('s');

        for (const auto value : std::string("local")) {
            scripts.paste(value);
        }

        scripts.key('\r');

        const auto page = scripts.render(24, 80);

        require(
            page.title.contains("local") &&
            std::any_of(page.actions.begin(), page.actions.end(), [](const auto& action) { return action.key == 'r' && action.enabled; }),
            "A saved native calculation must offer Run without a Minecraft connection."
        );

        scripts.key('r');

        require(runs == 5 && executed == "protocol 769\nshow 42\n", "TUI local execution must submit the exact reviewed source without a fabricated session.");
    }
    {
        m1tmc::TuiScripts scripts(access);

        scripts.open(7);
        scripts.key('n');

        for (unsigned index = 0; index < 300; ++index) {
            scripts.paste('a');
        }

        scripts.escape("\x1b[H");
        scripts.escape("\x1b[3~");
        scripts.paste('b');
        scripts.escape("\x1b[F");

        const auto page = scripts.render(24, 80);

        require(
            page.primary.caret &&
            page.primary.caret->column < 80 &&
            page.primary.first_column > 0 &&
            !page.primary.lines.front().starts_with("..."),
            "Long-line editing must keep a terminal caret visible without adding copyable markers."
        );

        const auto wider = scripts.render(40, 150);
        require(wider.primary.first_column < page.primary.first_column && wider.primary.caret && wider.primary.caret->column < 150, "Widening the terminal must reveal more source while retaining the caret.");
        require(scripts.render(40, 360).primary.first_column == 0, "A line that fits must become fully visible after resizing.");

        scripts.key(19);

        for (const auto value : std::string("example")) {
            scripts.paste(value);
        }

        scripts.key('\r');
        std::ifstream original(directory / "example.m1t");
        std::string contents;
        std::getline(original, contents);

        require(contents == "invalid externally changed file", "Save-as must not overwrite an existing named script.");
    }
    std::filesystem::remove_all(directory);
}

void test_script_page_navigation() {
    const auto directory = std::filesystem::temp_directory_path() / ("m1tmc-script-pages-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory);

    for (int index = 100; index < 125; ++index) {
        std::ofstream file(directory / ("script-" + std::to_string(index) + ".m1t"));
        file << "protocol 772\n";
    }
    m1tmc::ScriptWorkspaceAccess access;
    access.directory = directory;
    m1tmc::TuiScripts scripts(access);

    scripts.open(1);
    scripts.escape("\x1b[6~");
    scripts.key('\r');

    require(contains_line(render_test_page(scripts.render(24, 120), 120, 24), "script-110.m1t"), "PgDn must move by a page of saved scripts rather than one row.");

    scripts.key('f');
    scripts.escape("\x1b[5~");
    scripts.key('\r');

    require(contains_line(render_test_page(scripts.render(24, 120), 120, 24), "script-100.m1t"), "PgUp must return by the same page size.");

    std::filesystem::remove_all(directory);
}

}
