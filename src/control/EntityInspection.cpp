#include "control/EntityInspection.hpp"

#include <iomanip>
#include <sstream>

namespace m1tmc {

using std::ostringstream;
using std::string;
using std::string_view;

namespace {

string escaped(string_view value) {
    ostringstream output;
    for (const unsigned char character : value) {
        if (character >= 32 && character <= 126 && character != '\\' && character != '"') output << character;
        else output << "\\x" << std::hex << std::setfill('0') << std::setw(2) << static_cast<unsigned int>(character);
    }
    return output.str();
}

void print_stats(ostringstream& output, const EntityTrackerStats& stats) {
    output << "Original received traffic; injected sends and delivery records excluded.\n";
    output << "Retained: " << stats.entities << " lifetimes, " << stats.profiles << " profiles, " << stats.history << " events. Evicted: " << stats.evicted_entities << " lifetimes, " << stats.evicted_profiles << " profiles, " << stats.evicted_history << " events.\n";
    output << "Skipped full decoding: " << stats.skipped_packets << " packets (incomplete, malformed or over budget); " << stats.partial_references << " validated entity-ID prefixes retained.\n";
}

void print_entity(ostringstream& output, const EntityRecord& entity) {
    output << entity.id << " generation=" << entity.generation << " world=" << entity.world << ' ' << entity_state_name(entity.state);
    if (entity.local_player) output << " local_player";
    output << " name=" << (entity.name ? '"' + escaped(*entity.name) + '"' : "unknown");
    output << " uuid=" << entity.uuid.value_or("unknown") << " type=";
    if (entity.type_id) output << '#' << *entity.type_id;
    else output << "unknown";
    output << " first=" << entity.first_sequence << " last=" << entity.last_sequence;
    if (entity.name) output << " name_source=" << entity.name_source << " name_sequence=" << entity.name_sequence;
    output << '\n';
}

}

string describe_entities(const EntitySnapshot& snapshot) {
    if (!snapshot.enabled) return "Entity tracking is disabled. Enable the console or TUI before connecting.";
    ostringstream output;
    print_stats(output, snapshot.stats);
    output << snapshot.entries.size() << " of " << snapshot.matches << " matching lifetimes, newest first. reference_only means no spawn was observed.\n";
    for (const auto& entity : snapshot.entries) print_entity(output, entity);
    if (!snapshot.matches) output << "No retained entities match.\n";
    return output.str();
}

string describe_entity_history(const EntityHistorySnapshot& snapshot) {
    if (!snapshot.enabled) return "Entity tracking is disabled. Enable the console or TUI before connecting.";
    ostringstream output;
    print_stats(output, snapshot.stats);
    if (!snapshot.matching_lifetimes && !snapshot.matching_events) return output.str() + "No retained entity observations match this ID/generation.";
    output << snapshot.lifetimes.size() << " of " << snapshot.matching_lifetimes << " retained lifetimes; " << snapshot.entries.size() << " of " << snapshot.matching_events << " retained events, newest first.\n";
    for (const auto& entity : snapshot.lifetimes) print_entity(output, entity);
    for (const auto& entry : snapshot.entries) {
        output << entry.sequence << " generation=" << entry.generation << " world=" << entry.world << " elapsed_us=" << entry.elapsed_us;
        output << (entry.direction == PacketDirection::ClientToServer ? " c2s" : " s2c") << " id=0x" << std::hex << entry.packet_id << std::dec;
        output << ' ' << entry.packet_name << ' ' << entry.action << " name_at_event=" << (entry.name ? '"' + escaped(*entry.name) + '"' : "unknown");
        output << " uuid_at_event=" << entry.uuid.value_or("unknown") << '\n';
        if (!entry.detail.empty()) output << "  " << escaped(entry.detail) << '\n';
    }
    return output.str();
}

}
