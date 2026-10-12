#include "app/ProxyApplication.hpp"
#include "capture/CaptureComparison.hpp"
#include "capture/CaptureInspection.hpp"
#include "control/FingerprintFiles.hpp"
#include "control/PacketMutationArchive.hpp"
#include "control/PacketMutationInspection.hpp"
#include "protocol/ProtocolCoverage.hpp"
#include "ui/CaptureBrowser.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace {

using m1tmc::ProxyApplication;
using m1tmc::describe_packet_mutation_case;
using m1tmc::describe_packet_mutations;
using m1tmc::load_experiment_script;
using m1tmc::load_packet_mutations;
using m1tmc::parse_capture_inspection_options;
using m1tmc::parse_proxy_options;
using m1tmc::run_capture_browser;
using m1tmc::run_capture_comparison;
using m1tmc::run_capture_inspection;
using m1tmc::run_fingerprint_comparison;
using m1tmc::run_fingerprint_inspection;
using m1tmc::run_protocol_coverage;
using std::cerr;
using std::cout;
using std::errc;
using std::exception;
using std::from_chars;
using std::move;
using std::nullopt;
using std::optional;
using std::size_t;
using std::span;
using std::string_view;
using std::uint64_t;
using std::vector;

int inspect_mutations(span<const string_view> arguments) {
    if (arguments.size() == 1 && arguments[0] == "--help") {
        cout << "Usage: m1tmc inspect-mutations <path> [case-index]\nRegenerates and verifies a saved mutation batch locally. Nothing sent.\n";
        return 0;
    }
    if (arguments.empty() || arguments.size() > 2) {
        cerr << "Usage: m1tmc inspect-mutations <path> [case-index]\n";
        return 1;
    }
    const auto batch = load_packet_mutations(arguments[0]);
    if (!batch) {
        cerr << batch.error() << '\n';
        return 1;
    }
    if (arguments.size() == 1) {
        cout << describe_packet_mutations(*batch);
        return 0;
    }
    uint64_t index = 0;
    const auto value = arguments[1];
    const auto parsed = from_chars(value.data(), value.data() + value.size(), index);
    if (parsed.ec != errc{} || parsed.ptr != value.data() + value.size() || index == 0 || index > batch->cases.size()) {
        cerr << "Select a positive case index from the saved batch.\n";
        return 1;
    }
    cout << describe_packet_mutation_case(*batch, static_cast<size_t>(index));
    return 0;
}

int check_script(span<const string_view> arguments) {
    if (arguments.size() != 1) {
        cerr << "Usage: m1tmc script-check <path>\n";
        return 1;
    }
    const auto script = load_experiment_script(arguments[0]);
    if (!script) {
        cerr << script.error() << '\n';
        return 1;
    }
    cout << "Script syntax valid: " << script->steps.size() << " steps, " << script->sends << " send/replacement steps, "
         << script->duration_ms << " ms maximum waits/timeouts including send spacing. "
         << "Runtime values are checked when executed. Nothing sent.\n";
    return 0;
}

int inspect_capture(span<const string_view> arguments) {
    const auto options = parse_capture_inspection_options(arguments);
    if (options && options->tui) {
        return run_capture_browser(*options, cout, cerr);
    }
    return run_capture_inspection(arguments, cout, cerr);
}

optional<int> run_command(span<const string_view> arguments) {
    if (arguments.empty()) {
        return nullopt;
    }
    const auto command = arguments[0];
    const auto parameters = arguments.subspan(1);
    if (command == "inspect-fingerprint") {
        return run_fingerprint_inspection(parameters, cout, cerr);
    }
    if (command == "compare-fingerprints") {
        return run_fingerprint_comparison(parameters, cout, cerr);
    }
    if (command == "inspect-mutations") {
        return inspect_mutations(parameters);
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
    auto options = parse_proxy_options(arguments);
    if (!options) {
        cerr << options.error() << '\n';
        return 1;
    }
    ProxyApplication application(move(*options));
    application.run();
    return 0;
}

}

int main(int argc, char* argv[]) {
    const vector<string_view> arguments(argv + 1, argv + argc);
    try {
        const auto command_result = run_command(arguments);
        if (command_result.has_value()) {
            return *command_result;
        }
        return run_proxy(arguments);
    } catch (const exception& error) {
        cerr << "m1tmc could not start: " << error.what() << '\n';
        return 1;
    }
}
