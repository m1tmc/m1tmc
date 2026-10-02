#include "capture/PlayPacketCaptureOptions.hpp"

#include <charconv>
#include <utility>

namespace m1tmc {

using std::errc;
using std::expected;
using std::from_chars;
using std::int32_t;
using std::move;
using std::set;
using std::string;
using std::string_view;
using std::uint64_t;
using std::unexpected;

bool matches_capture_filter(const PlayPacketEvent& event, const PlayPacketCaptureOptions& options) {
    return (!options.direction || *options.direction == event.original.context.direction) && (options.packet_ids.empty() || options.packet_ids.contains(event.original.identifier));
}

expected<void, string> apply_capture_option(PlayPacketCaptureOptions& options, string_view option, string_view value) {
    if (option == "--capture-payload") {
        if (value != "full" && value != "metadata") return unexpected("Capture payload must be full or metadata.");
        options.payload_mode = value == "full" ? CapturePayloadMode::Full : CapturePayloadMode::Metadata;
        return {};
    }
    if (option == "--capture-direction") {
        if (value == "both") options.direction.reset();
        else if (value == "c2s") options.direction = PacketDirection::ClientToServer;
        else if (value == "s2c") options.direction = PacketDirection::ServerToClient;
        else return unexpected("Capture direction must be both, c2s or s2c.");
        return {};
    }
    if (option == "--capture-max-bytes") {
        uint64_t limit = 0;
        const auto parsed = from_chars(value.data(), value.data() + value.size(), limit);
        if (value.empty() || parsed.ec != errc{} || parsed.ptr != value.data() + value.size()) return unexpected("Capture byte limit must be a nonnegative integer; 0 means unlimited.");
        options.maximum_bytes = limit;
        return {};
    }
    if (option == "--capture-packets") {
        if (value == "all") {
            options.packet_ids.clear();
            return {};
        }
        if (value.empty() || value.size() > 4096) return unexpected("Capture packet list must contain comma-separated IDs or all.");
        set<int32_t> identifiers;
        while (true) {
            const auto separator = value.find(',');
            auto token = value.substr(0, separator);
            const bool hexadecimal = token.starts_with("0x") || token.starts_with("0X");
            if (hexadecimal) token.remove_prefix(2);
            if (token.empty()) return unexpected("Capture packet list contains an empty ID.");
            int32_t identifier = 0;
            const auto parsed = from_chars(token.data(), token.data() + token.size(), identifier, hexadecimal ? 16 : 10);
            if (parsed.ec != errc{} || parsed.ptr != token.data() + token.size() || identifier < 0) return unexpected("Capture packet IDs must be nonnegative 32-bit integers, decimal or 0x-prefixed hexadecimal.");
            identifiers.insert(identifier);
            if (separator == string_view::npos) break;
            value.remove_prefix(separator + 1);
        }
        options.packet_ids = move(identifiers);
        return {};
    }
    return unexpected("Unknown capture option: " + string(option));
}

}
