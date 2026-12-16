// SPDX-License-Identifier: MPL-2.0

#include "research/EntityTracker.hpp"

#include <algorithm>
#include <charconv>

namespace m1tmc {

using std::int32_t;
using std::size_t;
using std::string;
using std::string_view;
using std::uint64_t;
using std::vector;

namespace {

constexpr size_t MAXIMUM_HISTORY_LIFETIMES = 20;
constexpr size_t MAXIMUM_HISTORY_EVENTS = 40;

enum class EntitySearch { Any, Id, Name, Type, Uuid };

string ascii_lowercase(string_view value) {
    string result(value);

    for (char& character : result) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character + ('a' - 'A'));
        }
    }

    return result;
}

bool matches_entity(const EntityRecord& entity, EntitySearch search, string_view query, int32_t requested_id) {
    switch (search) {
        case EntitySearch::Id:
            return entity.id == requested_id;
        case EntitySearch::Name:
            return entity.name && ascii_lowercase(*entity.name).find(query) != string::npos;
        case EntitySearch::Type:
            return entity.type_name && ascii_lowercase(*entity.type_name).find(query) != string::npos;
        case EntitySearch::Uuid:
            return entity.uuid && entity.uuid->find(query) != string::npos;
        case EntitySearch::Any:
            return query.empty() ||
                ascii_lowercase(entity.name.value_or("")).find(query) != string::npos ||
                entity.uuid.value_or("").find(query) != string::npos ||
                ascii_lowercase(entity.type_name.value_or("")).find(query) != string::npos;
    }

    return false;
}

}

EntitySnapshot EntityTracker::snapshot(string_view filter, bool include_removed, std::size_t maximum_entries, std::span<const string> named_uuids) const {
    EntitySnapshot result;
    result.enabled = true;
    result.stats = stats();
    result.orientation = orientation;
    result.session = viewpoint_session;
    result.protocol_generation = viewpoint_generation;
    result.world_sequence = world_sequence;
    result.dimension = dimension;

    if (local_id) {
        const auto lifetime = current.find(*local_id);

        if (lifetime != current.end()) {
            const auto found = entities.find(lifetime->second);

            if (
                found != entities.end() &&
                found->second.local_player &&
                found->second.world == world &&
                is_open(found->second.state)
            ) {
                result.local_player = found->second;
            }
        }
    }

    const string folded_filter = ascii_lowercase(filter);
    string_view query = folded_filter;
    EntitySearch search = EntitySearch::Any;

    if (query.starts_with("id:")) {
        search = EntitySearch::Id;
        query.remove_prefix(3);
    } else if (query.starts_with("name:")) {
        search = EntitySearch::Name;
        query.remove_prefix(5);
    } else if (query.starts_with("uuid:")) {
        search = EntitySearch::Uuid;
        query.remove_prefix(5);
    } else if (query.starts_with("type:")) {
        search = EntitySearch::Type;
        query.remove_prefix(5);
    } else if (!query.empty()) {
        auto digits = query;

        if (digits.starts_with('-')) {
            digits.remove_prefix(1);
        }

        const bool numeric = !digits.empty() && std::ranges::all_of(digits, [](unsigned char value) { return value >= '0' && value <= '9'; });

        if (numeric) {
            search = EntitySearch::Id;
        }
    }

    int32_t requested_id = 0;

    if (search == EntitySearch::Id) {
        const auto parsed = std::from_chars(query.data(), query.data() + query.size(), requested_id);

        if (parsed.ec != std::errc{} || parsed.ptr != query.data() + query.size()) {
            return result;
        }
    }

    if (search == EntitySearch::Id && !include_removed) {
        const auto lifetime = current.find(requested_id);

        if (lifetime != current.end()) {
            const auto found = entities.find(lifetime->second);

            if (found != entities.end() && found->second.world == world && is_open(found->second.state)) {
                result.matches = 1;

                if (maximum_entries) {
                    result.entries.push_back(found->second);
                }
            }
        }

        return result;
    }

    vector<const EntityRecord*> selected;

    for (const auto& [generation, entity] : entities) {
        if (!include_removed && !is_open(entity.state)) {
            continue;
        }

        const bool named_match =
            (search == EntitySearch::Any || search == EntitySearch::Name) &&
            entity.uuid &&
            std::ranges::find(named_uuids, *entity.uuid) != named_uuids.end();

        if (named_match || matches_entity(entity, search, query, requested_id)) {
            selected.push_back(&entity);
        }
    }

    result.matches = selected.size();
    std::ranges::sort(selected, [](const EntityRecord* left, const EntityRecord* right) {
        if (left->last_sequence == right->last_sequence) {
            return left->generation > right->generation;
        }

        return left->last_sequence > right->last_sequence;
    });

    for (const EntityRecord* entity : selected) {
        if (result.entries.size() >= std::min(maximum_entries, size_t{1024})) {
            break;
        }

        result.entries.push_back(*entity);
    }

    return result;
}

EntityHistorySnapshot EntityTracker::history(int32_t id, uint64_t generation) const {
    EntityHistorySnapshot result;
    result.enabled = true;
    result.stats = stats();

    for (auto entry = entities.rbegin(); entry != entities.rend(); ++entry) {
        const EntityRecord& entity = entry->second;

        if (entity.id != id || (generation != 0 && entity.generation != generation)) {
            continue;
        }

        ++result.matching_lifetimes;

        if (result.lifetimes.size() < MAXIMUM_HISTORY_LIFETIMES) {
            result.lifetimes.push_back(entity);
        }
    }

    auto next = timeline.empty() ? 0 : counters.evicted_history % timeline.size();
    for (size_t remaining = timeline.size(); remaining > 0; --remaining) {
        if (next == 0) {
            next = timeline.size();
        }

        const auto& entry = timeline[--next];
        if (entry.id != id || (generation != 0 && entry.generation != generation)) {
            continue;
        }

        ++result.matching_events;

        if (result.entries.size() < MAXIMUM_HISTORY_EVENTS) {
            result.entries.push_back(entry);
        }
    }

    return result;
}

EntityTrackerStats EntityTracker::stats() const {
    auto result = counters;
    result.entities = entities.size();
    result.profiles = profiles.size();
    result.history = timeline.size();

    return result;
}

}
