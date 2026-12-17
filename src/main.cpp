// SPDX-License-Identifier: MPL-2.0

#include "app/ProxyApplication.hpp"

#include "capture/CaptureComparison.hpp"
#include "capture/CaptureInspection.hpp"
#include "control/FingerprintFiles.hpp"
#include "control/PacketTestRunWorkspace.hpp"
#include "control/PacketVariantArchive.hpp"
#include "control/PacketVariantInspection.hpp"
#include "platform/Files.hpp"
#include "protocol/ProtocolCoverage.hpp"
#include "ui/localization/Localization.hpp"
#include "ui/TuiPreferences.hpp"
#include "ui/workspaces/CaptureBrowser.hpp"

#ifdef _WIN32
#include "ui/WindowsAgentSetup.hpp"
#endif

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <exception>
#include <iostream>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace {

using m1tmc::community_messages;
using m1tmc::default_proxy_settings;
using m1tmc::default_proxy_settings_path;
using m1tmc::describe_packet_test_run;
using m1tmc::describe_packet_test_run_comparison;
using m1tmc::describe_packet_variant_case;
using m1tmc::describe_packet_variants;
using m1tmc::load_program;
using m1tmc::load_packet_test_run_evidence;
using m1tmc::load_packet_test_run_settings;
using m1tmc::load_packet_variants;
using m1tmc::load_proxy_settings;
using m1tmc::parse_capture_inspection_options;
using m1tmc::parse_proxy_options;
using m1tmc::proxy_usage;
using m1tmc::ProxyApplication;
using m1tmc::ProxySettings;
using m1tmc::run_capture_browser;
using m1tmc::run_capture_comparison;
using m1tmc::run_capture_inspection;
using m1tmc::run_fingerprint_comparison;
using m1tmc::run_fingerprint_inspection;
using m1tmc::run_protocol_coverage;
using m1tmc::serialize_packet_test_run_settings;
using std::cerr;
using std::cout;
using std::errc;
using std::exception;
using std::from_chars;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

int inspect_variants(span<const string_view> arguments) {
    if (arguments.size() == 1 && arguments[0] == "--help") {
        cout << community_messages().text("cli.mutation_usage") << m1tmc::community_messages().text("cli.mutation_help");
        return 0;
    }

    if (arguments.empty() || arguments.size() > 2) {
        cerr << community_messages().text("cli.mutation_usage");
        return 1;
    }

    const auto batch = load_packet_variants(arguments[0]);

    if (!batch) {
        cerr << batch.error() << '\n';
        return 1;
    }

    if (arguments.size() == 1) {
        cout << describe_packet_variants(*batch);
        return 0;
    }

    uint64_t index = 0;
    const auto value = arguments[1];
    const auto parsed = from_chars(value.data(), value.data() + value.size(), index);

    if (
        parsed.ec != errc{} ||
        parsed.ptr != value.data() + value.size() ||
        index == 0 ||
        index > batch->cases.size()) {
        cerr << m1tmc::community_messages().text("cli.mutation_index");
        return 1;
    }

    cout << describe_packet_variant_case(*batch, static_cast<size_t>(index));

    return 0;
}

int check_script(span<const string_view> arguments) {
    if (arguments.size() == 1 && arguments[0] == "--help") {
        cout << community_messages().text("cli.script_usage") << community_messages().text("cli.script_check_help");
        return 0;
    }

    if (arguments.size() != 1) {
        cerr << community_messages().text("cli.script_usage");
        return 1;
    }

    const auto script = load_program(arguments[0]);

    if (!script) {
        cerr << script.error() << '\n';
        return 1;
    }

    if (!program_requires_session(*script) || !script->protocol_version) {
        const auto steps = script->steps.size();
        const auto values = std::to_string(steps);
        if (!script->protocol_version) {
            cout << community_messages().text("cli.script_portable", {{"steps", values}}, steps);
        } else {
            cout << community_messages().text("cli.script_local", {{"steps", values}}, steps);
        }
        return 0;
    }

    cout << community_messages().text("cli.script_valid", {
        {"protocol", std::to_string(script->protocol_version)},
        {"steps", std::to_string(script->steps.size())},
        {"sends", std::to_string(script->sends)},
        {"duration", std::to_string(script->duration_ms)}
    }, script->steps.size());

    return 0;
}

int inspect_capture(span<const string_view> arguments) {
    const auto options = parse_capture_inspection_options(arguments);

    if (options && options->tui) {
        return run_capture_browser(*options, cout, cerr);
    }

    return run_capture_inspection(arguments, cout, cerr);
}

int test_result_files(string_view command, span<const string_view> arguments) {
    string usage = community_messages().text("cli.campaign_usage");

    if (command == "compare-campaigns") {
        usage = community_messages().text("cli.campaign_compare_usage");
    } else if (command == "inspect-campaign-settings") {
        usage = community_messages().text("cli.campaign_settings_usage");
    }

    if (arguments.size() == 1 && arguments[0] == "--help") {
        cout << usage << community_messages().text("cli.campaign_help");
        return 0;
    }

    if (
        arguments.empty() ||
        arguments.size() > 2 ||
        (command == "compare-campaigns" && arguments.size() != 2) ||
        (command == "inspect-campaign-settings" && arguments.size() != 1)
    ) {
        cerr << usage;
        return 1;
    }

    if (command == "inspect-campaign-settings") {
        const auto settings = load_packet_test_run_settings(arguments[0]);

        if (!settings) {
            cerr << settings.error() << '\n';
            return 1;
        }

        const auto text = serialize_packet_test_run_settings(*settings);

        if (!text) {
            cerr << text.error() << '\n';
            return 1;
        }

        cout << *text;
        return 0;
    }

    const auto before = load_packet_test_run_evidence(arguments[0]);

    if (!before) {
        cerr << before.error() << '\n';
        return 1;
    }

    if (command == "compare-campaigns") {
        const auto after = load_packet_test_run_evidence(arguments[1]);

        if (!after) {
            cerr << after.error() << '\n';
            return 1;
        }

        cout << describe_packet_test_run_comparison(*before, *after);
        return 0;
    }

    optional<size_t> index;

    if (arguments.size() == 2) {
        size_t number = 0;
        const auto value = arguments[1];
        const auto parsed = from_chars(value.data(), value.data() + value.size(), number);

        if (
            parsed.ec != errc{} ||
            parsed.ptr != value.data() + value.size() ||
            number < before->options.first_case ||
            number > before->options.last_case) {
            cerr << community_messages().text("cli.campaign_index");
            return 1;
        }

        index = number;
    }

    cout << describe_packet_test_run(*before, index);

    return 0;
}

optional<int> run_command(span<const string_view> arguments) {
    if (arguments.empty()) {
        return nullopt;
    }

    const auto command = arguments[0];
    const auto parameters = arguments.subspan(1);

    if (command == "--version" && parameters.empty()) {
        cout << "m1tmc Community " << M1TMC_VERSION << '\n';
        return 0;
    }

    if (command == "--help" && parameters.empty()) {
        cout << proxy_usage() << '\n';
        return 0;
    }

    if (command == "inspect-campaign" || command == "compare-campaigns" || command == "inspect-campaign-settings") {
        return test_result_files(command, parameters);
    }

    if (command == "inspect-fingerprint") {
        return run_fingerprint_inspection(parameters, cout, cerr);
    }

    if (command == "compare-fingerprints") {
        return run_fingerprint_comparison(parameters, cout, cerr);
    }

    if (command == "inspect-mutations") {
        return inspect_variants(parameters);
    }

    if (command == "script-run") {
        if (parameters.size() == 1 && parameters[0] == "--help") {
            cout << community_messages().text("cli.script_run_usage") << community_messages().text("cli.script_run_help");
            return 0;
        }

        const bool outputs = parameters.size() >= 3 && parameters[parameters.size() - 2] == "--allow-outputs";
        const auto count = parameters.size() - (outputs ? 2 : 0);

        if (!count) {
            cerr << community_messages().text("cli.script_run_usage");
            return 1;
        }

        m1tmc::ProxyOptions options;
        options.program_path = parameters[0];

        if (outputs) {
            options.access_path = parameters.back();
        }

        auto recordings = parameters.subspan(1, count - 1);
        if (!recordings.empty() && recordings.front() != "--recording") {
            options.inputs_path = recordings.front();
            recordings = recordings.subspan(1);
        }

        try {
            ProxyApplication application(std::move(options));
            application.run_program(recordings);
            return 0;
        } catch (const exception& error) {
            cerr << error.what() << '\n';
            return 1;
        }
    }

    if (command == "script-check") {
        return check_script(parameters);
    }

    if (command == "protocol-coverage") {
        return run_protocol_coverage(parameters, cout, cerr);
    }

    if (command == "compare-packets") {
        return run_capture_comparison(parameters, cout, cerr);
    }

    if (command == "inspect-capture") {
        return inspect_capture(parameters);
    }

    return nullopt;
}

int run_proxy(span<const string_view> arguments) {
    if (arguments.empty() || (arguments.size() == 2 && arguments.front() == "--allow-outputs")) {
        const auto file = default_proxy_settings_path();
        auto settings = load_proxy_settings(file);
        ProxySettings initial_settings = default_proxy_settings();
        string settings_error;

        if (settings) {
            initial_settings = std::move(*settings);
        } else {
            settings_error = settings.error();
        }

        m1tmc::ProxyOptions options;
        if (!arguments.empty()) {
            options.access_path = arguments.back();
        }

        ProxyApplication application(std::move(options));
        application.run_interactive(std::move(initial_settings), file, std::move(settings_error));
        return 0;
    }

    auto options = parse_proxy_options(arguments);

    if (!options) {
        cerr << options.error() << '\n';
        return 1;
    }

#ifdef _WIN32
    if (options->agent_socket) {
        const auto warning = m1tmc::windows_agent_setup_warning(*options->agent_socket);
        if (!warning.empty()) {
            cerr << warning << '\n';
        }
    }
#endif
    ProxyApplication application(std::move(*options));
    application.run();

    return 0;
}

}

int main(int argc, char* argv[]) {
    vector<string_view> arguments(argv + 1, argv + argc);

    try {
        const char* environment_language = std::getenv("M1TMC_LANGUAGE");
        const auto preferences = m1tmc::load_tui_preferences(m1tmc::default_tui_preferences_path());
        string language = preferences ? preferences->language : "en";

        if (environment_language && *environment_language) {
            language = environment_language;
        }

        if (!arguments.empty() && arguments.front() == "--language") {
            if (arguments.size() < 2) {
                cerr << "--language requires a language tag.\n";
                return 1;
            }

            language = arguments[1];
            arguments.erase(arguments.begin(), arguments.begin() + 2);
        }

        const auto configuration = m1tmc::configuration_directory();
        const auto catalogs = configuration.empty() ? std::filesystem::path{} : configuration / "translations";
        m1tmc::community_messages() = m1tmc::Localization(language, catalogs);

        if (!m1tmc::community_messages().warning().empty()) {
            cerr << m1tmc::community_messages().warning() << '\n';
        }

        const auto command_result = run_command(arguments);

        if (command_result.has_value()) {
            return *command_result;
        }

        return run_proxy(arguments);
    } catch (const exception& error) {
        cerr << m1tmc::community_messages().text("cli.start_failed", {{"reason", error.what()}}) << '\n';
        return 1;
    }
}
