#include "app/ProxyApplication.hpp"
#include "capture/CaptureComparison.hpp"
#include "capture/CaptureInspection.hpp"
#include "control/FingerprintFiles.hpp"
#include "control/PacketMutationArchive.hpp"
#include "control/PacketMutationInspection.hpp"
#include "protocol/ProtocolCoverage.hpp"
#include "ui/CaptureBrowser.hpp"

#include <charconv>
#include <exception>
#include <iostream>
#include <span>
#include <utility>
#include <vector>

namespace {

using std::cerr;
using std::cout;
using std::span;
using std::string_view;

int inspect_mutations(span<const string_view> arguments) {
    if (arguments.size() == 1 && arguments[0] == "--help") {
        cout << "Usage: m1tmc inspect-mutations <path> [case-index]\nRegenerates and verifies a saved mutation batch locally. Nothing sent.\n";
        return 0;
    }
    if (arguments.empty() || arguments.size() > 2) {
        cerr << "Usage: m1tmc inspect-mutations <path> [case-index]\n";
        return 1;
    }
    const auto batch = m1tmc::load_packet_mutations(arguments[0]);
    if (!batch) {
        cerr << batch.error() << '\n';
        return 1;
    }
    if (arguments.size() == 1) cout << m1tmc::describe_packet_mutations(*batch);
    else {
        std::uint64_t index = 0;
        const auto value = arguments[1];
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), index);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !index || index > batch->cases.size()) {
            cerr << "Select a positive case index from the saved batch.\n";
            return 1;
        }
        cout << m1tmc::describe_packet_mutation_case(*batch, static_cast<std::size_t>(index));
    }
    return 0;
}

int check_script(span<const string_view> arguments) {
    if (arguments.size() != 1) {
        cerr << "Usage: m1tmc script-check <path>\n";
        return 1;
    }
    const auto script = m1tmc::load_experiment_script(arguments[0]);
    if (!script) {
        cerr << script.error() << '\n';
        return 1;
    }
    cout << "Script syntax valid: " << script->steps.size() << " steps, " << script->sends << " send/replacement steps, " << script->duration_ms << " ms maximum waits/timeouts including send spacing. Runtime values are checked when executed. Nothing sent.\n";
    return 0;
}

}

int main(int argc, char* argv[]) {
    const std::vector<string_view> arguments(argv + 1, argv + argc);
    try {
        if (!arguments.empty()) {
            const auto command = arguments[0];
            const span<const string_view> parameters(arguments.data() + 1, arguments.size() - 1);
            if (command == "inspect-fingerprint") return m1tmc::run_fingerprint_inspection(parameters, cout, cerr);
            if (command == "compare-fingerprints") return m1tmc::run_fingerprint_comparison(parameters, cout, cerr);
            if (command == "inspect-mutations") return inspect_mutations(parameters);
            if (command == "script-check") return check_script(parameters);
            if (command == "protocol-coverage") return m1tmc::run_protocol_coverage(parameters, cout, cerr);
            if (command == "compare-packets") return m1tmc::run_capture_comparison(parameters, cout, cerr);
            if (command == "inspect-capture") {
                const auto options = m1tmc::parse_capture_inspection_options(parameters);
                if (options && options->tui) return m1tmc::run_capture_browser(*options, cout, cerr);
                return m1tmc::run_capture_inspection(parameters, cout, cerr);
            }
        }
        auto options = m1tmc::parse_proxy_options(arguments);
        if (!options) {
            cerr << options.error() << '\n';
            return 1;
        }
        m1tmc::ProxyApplication application(std::move(*options));
        application.run();
        return 0;
    } catch (const std::exception& error) {
        cerr << "m1tmc could not start: " << error.what() << '\n';
        return 1;
    }
}
