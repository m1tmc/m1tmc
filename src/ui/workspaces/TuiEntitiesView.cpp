// SPDX-License-Identifier: MPL-2.0

#include "ui/workspaces/TuiEntities.hpp"

#include "ui/localization/Localization.hpp"

#include "research/EntityGeometry.hpp"

#include "protocol/EntityType.hpp"
#include "ui/components/TuiLayout.hpp"

#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <utility>

namespace m1tmc {

using std::int32_t;
using std::min;
using std::optional;
using std::ostringstream;
using std::size_t;
using std::string;
using std::string_view;
using std::to_string;
using std::vector;

namespace {

string packet_id(int32_t identifier) {
    ostringstream output;
    output << "0x" << std::hex << identifier;

    return output.str();
}

string elapsed(std::int64_t microseconds) {
    ostringstream output;
    output << std::fixed << std::setprecision(3) << static_cast<double>(microseconds) / 1000000 << "s";

    return output.str();
}

bool closed_lifetime(EntityState state) {
    return state == EntityState::Removed ||
        state == EntityState::Superseded ||
        state == EntityState::WorldReset ||
        state == EntityState::EvidenceGap;
}

string compact_position(const EntityPosition& position) {
    ostringstream output;
    output << std::fixed << std::setprecision(2) << position.x << ", " << position.y << ", " << position.z;

    return output.str();
}

string event_label(const EntityHistoryEntry& event) {
    if (event.action == "spawn") {
        return community_messages().text("tui.entities.spawned");
    }

    if (event.action == "remove") {
        return community_messages().text("tui.entities.despawned");
    }

    if (event.action == "superseded") {
        return community_messages().text("tui.entities.id_reused_lifetime_closed");
    }

    if (event.action == "world_reset") {
        return community_messages().text("tui.entities.world_changed_lifetime_closed");
    }

    if (event.action == "first_position") {
        return community_messages().text("tui.entities.position_observed");
    }

    if (event.action == "position") {
        return event.packet_name == "entity_teleport" ? community_messages().text("tui.entities.teleported") : community_messages().text("tui.entities.movement");
    }

    if (event.action == "partial_reference") {
        return community_messages().text("tui.entities.partially_decoded_packet");
    }

    if (event.packet_name == "entity_metadata") {
        return community_messages().text("tui.entities.metadata");
    }

    if (event.packet_name == "entity_equipment") {
        return community_messages().text("tui.entities.equipment");
    }

    if (event.packet_name == "entity_effect") {
        return community_messages().text("tui.entities.effect_received");
    }

    if (event.packet_name == "remove_entity_effect") {
        return community_messages().text("tui.entities.effect_removed");
    }

    if (event.action == "local_player") {
        return community_messages().text("tui.entities.local_player");
    }

    if (event.action == "profile") {
        return community_messages().text("tui.entities.player_identified");
    }

    if (event.action == "vitals") {
        return community_messages().text("tui.entities.vitals");
    }

    return event.packet_name;
}

string event_summary(const EntityHistoryEntry& event) {
    if (event.action == "position" || event.action == "first_position" || event.action == "spawn") {
        if (!event.position_issue.empty()) {
            return community_messages().text("tui.entities.position_unavailable", {{"event_position_issue", event.position_issue}});
        }

        if (event.position) {
            return community_messages().text("tui.entities.xyz", {{"event_position", compact_position(*event.position)}});
        }

        return community_messages().text("tui.entities.position_not_observed");
    }

    return event.detail;
}

void overview_observations(vector<string>& lines, const EntityRecord& entity, bool paused) {
    auto show = [&](const EntityObservation& observation) {
        const auto& meaning = *observation.meaning;
        lines.push_back(meaning.label + ": " + meaning.value + (observation.stale || closed_lifetime(entity.state) ? community_messages().text("tui.entities.stale") : "") + (paused ? community_messages().text("tui.entities.snapshot") : ""));
    };
    const std::pair<EntityObservationGroup, string> groups[] {
        {EntityObservationGroup::Contents, community_messages().text("tui.entities.contents")},
        {EntityObservationGroup::Vitals, community_messages().text("tui.entities.vitals")},
        {EntityObservationGroup::Appearance, community_messages().text("tui.connection.appearance")},
        {EntityObservationGroup::State, community_messages().text("tui.entities.observed_state")},
        {EntityObservationGroup::Relationships, community_messages().text("tui.entities.relationships")},
        {EntityObservationGroup::Effects, community_messages().text("tui.entities.effects_received_observations")},
        {EntityObservationGroup::Equipment, community_messages().text("tui.entities.equipment_observed")}
    };

    for (const auto& [group, title] : groups) {
        bool heading = false;
        string_view first;

        if (group == EntityObservationGroup::Vitals) {
            first = "Health";
        } else if (group == EntityObservationGroup::State) {
            first = "Metadata: pose";
        }
        auto append = [&](const EntityObservation& observation) {
            if (!observation.meaning || observation.meaning->group != group) {
                return;
            }

            if (!heading) {
                lines.emplace_back("");
                lines.emplace_back(title);
                heading = true;
            }

            show(observation);
        };

        if (const auto found = entity.observations.find(string(first)); found != entity.observations.end()) {
            append(found->second);
        }

        for (const auto& [key, observation] : entity.observations) {
            if (key != first) {
                append(observation);
            }
        }

        if (heading && group == EntityObservationGroup::Effects) {
            lines.emplace_back(community_messages().text("tui.entities.effect_expiry_is_not_tracked"));
        }
    }

    const auto raw = std::ranges::count_if(entity.observations, [](const auto& entry) { return !entry.second.meaning; });

    if (raw) {
        lines.emplace_back("");
        lines.push_back(community_messages().text("tui.entities.uninterpreted_observations_decoded_values_meaning_unverified", {}, raw));

        for (const auto& [key, observation] : entity.observations) {
            if (!observation.meaning) {
                lines.push_back(key + ": " + observation.value + (observation.stale || closed_lifetime(entity.state) ? community_messages().text("tui.entities.stale") : "") + (paused ? community_messages().text("tui.entities.snapshot") : ""));
            }
        }
    }

    if (entity.observations.empty()) {
        lines.emplace_back(community_messages().text("tui.entities.no_state_effects_or_equipment_observed_yet"));
    }
}

void position_lines(vector<string>& lines, const optional<EntityPosition>& position, string_view issue, EntityState state, bool paused) {
    if (!position) {
        lines.emplace_back(community_messages().text("tui.entities.xyz_unknown_no_absolute_position_observed"));
    } else {
        ostringstream output;
        output << std::setprecision(17) << "XYZ: x=" << position->x << " y=" << position->y << " z=" << position->z;
        lines.push_back(output.str());
    }

    string status = community_messages().text("tui.entities.position_last_observed");

    if (closed_lifetime(state)) {
        status = string(position ? community_messages().text("tui.entities.position_stale_lifetime") : community_messages().text("tui.entities.position_unknown_lifetime")) + string(entity_state_name(state));
    } else if (!issue.empty()) {
        status = (position ? community_messages().text("tui.entities.position_stale", {{"issue", string(issue)}}) : community_messages().text("tui.entities.position_unknown_3", {{"issue", string(issue)}}));
    } else if (!position) {
        status = community_messages().text("tui.entities.position_unknown");
    }

    if (paused) {
        status += community_messages().text("tui.entities.paused_snapshot");
    }

    lines.push_back(std::move(status));

    if (position) {
        lines.push_back(community_messages().text("tui.entities.position_evidence_sequence", {{"position_packet_name", position->packet_name}, {"position_sequence", to_string(position->sequence)}, {"position_elapsed_us", elapsed(position->elapsed_us)}}));
        lines.push_back(string(position->direction == PacketDirection::ClientToServer ? community_messages().text("tui.entities.client_reported") : community_messages().text("tui.entities.server_reported")) + (position->relative ? community_messages().text("tui.entities.relative_update", {{"sequence", to_string(position->anchor_sequence)}}) : community_messages().text("tui.entities.absolute_update")));
    }
}

void observation_lines(vector<string>& lines, const EntityRecord& entity, bool paused) {
    lines.emplace_back("");
    lines.emplace_back(community_messages().text("tui.entities.latest_lifetime_observations_received_originals"));
    auto show = [&](const string& key) {
        string label = key;

        if (key == "Health") {
            label = community_messages().text("tui.entities.health");
        } else if (key == "Food") {
            label = community_messages().text("tui.entities.food");
        } else if (key == "Food saturation") {
            label = community_messages().text("tui.entities.food_saturation");
        }

        const auto found = entity.observations.find(key);

        if (found == entity.observations.end()) {
            lines.push_back(community_messages().text("tui.entities.unknown_not_observed", {{"key", label}}));

            return;
        }

        const auto& value = found->second;
        lines.push_back(label + ": " + value.value + (closed_lifetime(entity.state) || value.stale ? community_messages().text("tui.entities.stale") : "") + (paused ? community_messages().text("tui.entities.snapshot") : ""));

        if (value.metadata_index) {
            lines.push_back((value.serializer_id ? community_messages().text("tui.entities.index_serializer_2", {{"value_metadata_index", to_string(*value.metadata_index)}, {"value_serializer", value.serializer}, {"value_serializer_id", to_string(*value.serializer_id)}, {"value_field_type", value.field_type}}) : community_messages().text("tui.entities.index_serializer_3", {{"value_metadata_index", to_string(*value.metadata_index)}, {"value_serializer", value.serializer}, {"value_field_type", value.field_type}})));
        }

        lines.push_back(community_messages().text("tui.entities.sequence", {{"value_packet_name", value.packet_name}, {"value_sequence", to_string(value.sequence)}, {"value_elapsed_us", elapsed(value.elapsed_us)}}));
    };
    show("Health");

    if (entity.local_player) {
        show("Food");
        show("Food saturation");
    } else {
        lines.emplace_back(community_messages().text("tui.entities.food_saturation_unknown_local_player_vitals_only"));
    }

    bool equipment = false;
    bool effects = false;

    for (const auto& [key, value] : entity.observations) {
        if (key == "Health" || key == "Food" || key == "Food saturation") {
            continue;
        }

        equipment |= key.starts_with("Equipment:");
        effects |= key.starts_with("Effect:");
        show(key);
    }

    lines.push_back(equipment ? community_messages().text("tui.entities.other_equipment_slots_unknown_unless_explicitly_observed") : community_messages().text("tui.entities.equipment_unknown_no_slots_observed"));

    if (!effects) {
        lines.emplace_back(community_messages().text("tui.entities.effects_unknown_no_updates_observed"));
    }

    for (const auto& [group, sequence] : entity.observation_gaps) {
        lines.push_back(community_messages().text("tui.entities.observation_gap_update_unreadable_sequence", {{"group", group}, {"sequence", to_string(sequence)}}));
    }

    if (entity.omitted_observations) {
        lines.push_back(community_messages().text("tui.entities.observation_capacity_reached_new_field_updates_omitted", {{"entity_omitted_observations", to_string(entity.omitted_observations)}}));
    }

    lines.emplace_back(community_messages().text("tui.entities.full_component_nbt_data_timeline_original_packet_while_retained"));
}

}

TuiPage TuiEntities::render(size_t rows, size_t columns, const TuiPaneSize& byte_pane, bool toolbar) {
    if (inspector.visible) {
        auto page = inspector.render(rows, columns, byte_pane, toolbar);
        page.shortcuts = {community_messages().text("tui.entities.u_b_packet_details_n_create_draft_esc_packets")};
        page.actions.push_back({community_messages().text("tui.entities.n_draft"), 'n'});

        if (!message.empty()) {
            if (packet_view) {
                page.primary = page.secondary;
                page.secondary = {};
            }

            page.message = message;
        }

        return page;
    }

    TuiPage page;
    page.investigation = true;
    page.resizable = true;
    page.primary.paused = paused;
    page.stacked = columns < 110;
    page.title = packet_view ? community_messages().text("tui.entities.entities_original_packet") : community_messages().text("tui.preferences.entities");

    if (!session) {
        page.title += community_messages().text("tui.entities.choose_a_minecraft_connection");
    } else {
        page.title += paused ? community_messages().text("tui.entities.paused_snapshot") : community_messages().text("tui.entities.live");
    }
    const bool enabled = history_id ? timeline.enabled : entities.enabled;
    const auto& stats = history_id ? timeline.stats : entities.stats;

    if (history_id) {
        page.status.push_back(community_messages().text("tui.entities.id_lifetime_lifetimes_events", {{"history_id", to_string(*history_id)}, {"history_generation", to_string(history_generation)}, {"lifetimes_count", to_string(lifetimes.size())}, {"matching_lifetimes", to_string(matching_lifetimes)}, {"timeline_entries_count", to_string(timeline.entries.size())}, {"timeline_matching_events", to_string(timeline.matching_events)}}));
    } else {
        const char* lifetime_key = "tui.entities.open_lifetimes_matches_filter";

        if (include_closed) {
            lifetime_key = filter.empty() ? "tui.entities.all_retained_lifetimes_matches_filter_any" : "tui.entities.all_retained_lifetimes_matches_filter";
        } else if (filter.empty()) {
            lifetime_key = "tui.entities.open_lifetimes_matches_filter_any";
        }

        page.status.push_back(community_messages().text(lifetime_key, {{"entities_entries_count", to_string(entities.entries.size())}, {"entities_matches", to_string(entities.matches)}, {"state_2", filter}}));
    }

    if (!history_id && entities.matches > entities.entries.size()) {
        page.status.back() += community_messages().text("tui.entities.sorting_shown_subset");
    }

    page.primary.title = history_id ? community_messages().text("tui.entities.entity_events") : community_messages().text("tui.entities.entity_lifetimes");
    page.primary.wrap = false;
    page.primary.selectable = true;
    page.primary.focused = true;
    page.primary.selected = history_id ? event_index : selected;
    page.primary.list_generation = session.value_or(0);
    page.primary_columns = min(columns * 55 / 100, size_t{90});
    const bool show_xyz = (page.stacked ? columns : page.primary_columns) >= 88;

    if (history_id) {
        page.primary.heading = community_messages().text("tui.entities.sequence_event_observed_value");

        for (const auto& event : timeline.entries) {
            page.primary.lines.push_back(to_string(event.sequence) + " " + event_label(event) + " | " + event_summary(event));
            page.primary.styles.push_back({
                {0, to_string(event.sequence).size(), TuiTone::Muted},
                {to_string(event.sequence).size() + 1, event_label(event).size(), event.action == "remove" ? TuiTone::Modified : TuiTone::Accent}
            });
        }
    } else {
        page.primary.heading = tui_pad_columns(community_messages().text("tui.table.entity_id"), 12) + tui_pad_columns(community_messages().text("tui.table.entity"), 26) + community_messages().text("tui.table.distance") + (show_xyz ? "     XYZ" : "");

        for (const auto& entity : entities.entries) {
            const auto label = alias(entity);
            const string identity = terminal_text((label ? community_messages().text("tui.entities.local", {{"label", *label}}) : "") + entity_label(entity), 25);
            ostringstream prefix;
            prefix << std::left << std::setw(12) << entity.id;
            string row = prefix.str() + identity + string(26 - static_cast<size_t>(ftxui::string_width(identity)), ' ');
            const auto range = distance(entity);
            ostringstream range_text;

            if (range) {
                range_text << std::fixed << std::setprecision(1) << *range;
            } else {
                range_text << "--";
            }

            row += range_text.str();

            if (show_xyz && entity.position) {
                row += string(range_text.str().size() < 12 ? 12 - range_text.str().size() : 1, ' ');
                row += compact_position(*entity.position);
            } else if (show_xyz) {
                row += community_messages().text("tui.entities.not_observed");
            }

            if (entity.state != EntityState::Spawned) {
                row += " [" + string(entity_state_name(entity.state)) + ']';
            }

            if (entity.local_player) {
                row += community_messages().text("tui.entities.you");
            }

            if (closed_lifetime(entity.state) || !entity.position_issue.empty()) {
                row += entity.position ? community_messages().text("tui.entities.stale") : community_messages().text("tui.entities.position_unknown_2");
            }

            page.primary.row_keys.push_back(to_string(entity.generation));
            page.primary.lines.push_back(std::move(row));
            page.primary.styles.push_back({
                {12, identity.size(), TuiTone::Value},
                {12 + identity.size(), page.primary.lines.back().size() - 12 - identity.size(), TuiTone::Field}
            });
        }
    }

    const bool selection = !page.primary.lines.empty();

    if (!selection) {
        page.primary.selectable = false;
        string empty = community_messages().text("tui.entities.no_entities_observed_yet");

        if (!session) {
            empty = community_messages().text("tui.entities.no_minecraft_connection_selected_entity_snapshots_were_cleared");
        } else if (!enabled) {
            empty = community_messages().text("tui.entities.entity_tracking_unavailable");
        } else if (history_id) {
            empty = community_messages().text("tui.entities.no_retained_entity_events_older_events_may_have_expired");
        } else if (!filter.empty()) {
            empty = community_messages().text("tui.entities.no_matching_lifetimes_change_or_clear_the_filter");
        } else if (!include_closed && entities.stats.entities > 0) {
            empty = community_messages().text("tui.entities.no_open_lifetimes_include_closed_to_inspect_history");
        } else if (entities.stats.evicted_entities > 0) {
            empty = community_messages().text("tui.entities.no_retained_lifetimes_earlier_entity_data_expired");
        }

        page.primary.lines = {std::move(empty)};
    }

    if (packet_view) {
        page.secondary.title = community_messages().text("tui.entities.original_packet");
    } else if (technical_details) {
        page.secondary.title = community_messages().text("tui.workspace.technical_details");
    } else {
        page.secondary.title = history_id ? community_messages().text("tui.entities.event_at_observation") : community_messages().text("tui.entities.entity_overview");
    }
    page.secondary.offset = detail_offset;

    if (enabled) {
        page.secondary.lines = details();
    } else if (session) {
        page.secondary.lines = {community_messages().text("tui.entities.entity_tracking_unavailable_for_this_session")};
    } else {
        page.secondary = {};
        page.primary.compact = true;
        page.resizable = false;
    }

    for (const auto& line : page.secondary.lines) {
        const auto separator = line.find(": ");
        page.secondary.styles.push_back(separator == string::npos ? vector<TuiStyledRange>{} : vector<TuiStyledRange>{{0, separator, TuiTone::Muted}});
    }

    if (technical_details && session) {
        page.secondary.lines.push_back(community_messages().text("tui.entities.skipped_packets_partial_id_references_profiles_evicted", {{"stats_skipped_packets", to_string(stats.skipped_packets)}, {"stats_partial_references", to_string(stats.partial_references)}, {"stats_evicted_profiles", to_string(stats.evicted_profiles)}}));
        page.secondary.lines.push_back(community_messages().text("tui.entities.retained_lifetimes_events_evicted", {{"stats_entities", to_string(stats.entities)}, {"stats_history", to_string(stats.history)}, {"stats_evicted_entities", to_string(stats.evicted_entities)}, {"stats_evicted_history", to_string(stats.evicted_history)}}));
    }

    page.message = message;

    if (message.empty() && !alias_error.empty()) {
        page.message = alias_error;
    }

    page.shortcuts = {community_messages().text("tui.entities.arrows_select_details_esc_back", {{"details_keys", "{ }"}})};
    page.actions = {
        {community_messages().text("tui.entities.enter_timeline"), '\r', selection, false, false, true},
        {community_messages().text("tui.terminallog.filter_2"), '/'},
        {include_closed ? community_messages().text("tui.entities.a_open_lifetimes") : community_messages().text("tui.entities.a_include_closed"), 'a'},
        {community_messages().text("tui.terminallog.x_clear_filter"), 'x'},
        {paused ? community_messages().text("tui.terminallog.space_resume_live") : community_messages().text("tui.terminallog.space_pause_view"), ' '}
    };

    if (packet_view) {
        page.actions = {{community_messages().text("tui.model.u_bytes"), 'u'}, {community_messages().text("tui.entities.n_draft"), 'n'}, {community_messages().text("tui.entities.b_timeline"), 'b'}};
    } else if (history_id) {
        page.actions = {
            {community_messages().text("tui.entities.enter_original_packet"), '\r', selection, false, false, true},
            {community_messages().text("tui.campaigns.u_inspect_bytes"), 'u', selection},
            {community_messages().text("tui.entities.n_create_draft"), 'n', selection},
            {community_messages().text("tui.entities.previous_lifetime"), '[', lifetime_index > 0},
            {community_messages().text("tui.entities.next_lifetime"), ']', lifetime_index + 1 < lifetimes.size()},
            {community_messages().text("tui.entities.b_entity_list"), 'b'}
        };
    }

    if (!packet_view) {
        page.actions.push_back({
            technical_details ? community_messages().text("tui.entities.m_overview") : community_messages().text("tui.entities.m_technical_details"),
            'm',
            selected_entity() != nullptr || selected_event() != nullptr
        });
        const auto* entity = selected_entity();
        page.actions.push_back({
            community_messages().text("tui.entities.r_name_save_alias"),
            'r',
            entity && entity->uuid && server && entity_alias_server_key(*server) && !access.aliases_file.empty() && alias_error.empty()
        });
    }

    if (!session) {
        page.status.clear();
        page.shortcuts.clear();
        std::erase_if(page.actions, [](const TuiAction& action) { return !action.enabled; });
    } else if (!history_id && !packet_view && !input_active()) {
        page.sections = {
            {community_messages().text("tui.entities.i_id"), 'i', true, sort == Sort::Id},
            {community_messages().text("tui.entities.t_name_type"), 't', true, sort == Sort::Name},
            {community_messages().text("tui.entities.d_distance"), 'd', true, sort == Sort::Distance},
            {descending ? community_messages().text("tui.entities.v_descending") : community_messages().text("tui.entities.v_ascending"), 'v'}
        };
    }

    if (editing_alias) {
        const string label = community_messages().text("tui.entities.local_alias_enter_save_empty_clears_ctrl_u_clear");
        const size_t available = columns > tui_character_column(label, label.size()) ? columns - tui_character_column(label, label.size()) : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.actions = {{community_messages().text("tui.entities.enter_save_alias"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
    }

    if (editing_filter) {
        const string label = community_messages().text("tui.entities.filter_enter_apply_ctrl_u_clear_esc_cancel");
        const size_t available = columns > tui_character_column(label, label.size()) ? columns - tui_character_column(label, label.size()) : 0;
        page.prompt = label + tui_text_tail(input, available);
        page.actions = {{community_messages().text("tui.workspace.enter_apply"), '\r'}, {community_messages().text("tui.workspace.esc_cancel"), TERMINAL_KEY_ESCAPE}};
    }

    page.primary_rows = min({std::max(size_t{1}, page.primary.lines.size()), size_t{5}, std::max(size_t{1}, tui_panel_rows(page, rows) / 2)});

    return page;
}

vector<string> TuiEntities::details() const {
    vector<string> lines;

    if (packet_view && packet) {
        const auto* event = selected_event();
        lines.push_back(community_messages().text("tui.entities.original_received_packet_sequence", {{"packet_sequence", to_string(packet->sequence)}}));
        lines.push_back((packet->context.direction == PacketDirection::ClientToServer ? community_messages().text("tui.entities.c2s_protocol_payload_bytes", {{"context_protocol_version", to_string(packet->context.protocol_version)}, {"packet_identifier", packet_id(packet->packet.identifier)}, {"packet_payload_count", to_string(packet->packet.payload.size())}}) : community_messages().text("tui.entities.s2c_protocol_payload_bytes", {{"context_protocol_version", to_string(packet->context.protocol_version)}, {"packet_identifier", packet_id(packet->packet.identifier)}, {"packet_payload_count", to_string(packet->packet.payload.size())}})));

        if (event) {
            lines.push_back(community_messages().text("tui.entities.entity_lifetime_world", {{"event_id", to_string(event->id)}, {"event_generation", to_string(event->generation)}, {"event_world", to_string(event->world)}}));
            lines.push_back(community_messages().text("tui.entities.name_at_event", {{"value_or_unknown", event->name.value_or(community_messages().text("tui.entities.unknown_2"))}}));
            lines.push_back(community_messages().text("tui.entities.uuid_at_event", {{"value_or_unknown", event->uuid.value_or(community_messages().text("tui.entities.unknown_2"))}}));
            lines.push_back(community_messages().text("tui.entities.type_at_event", {{"value_or_unknown", event->type_name.value_or(community_messages().text("tui.entities.unknown_2"))}}));
            position_lines(lines, event->position, event->position_issue, event->state, true);
        }

        lines.emplace_back(community_messages().text("tui.entities.pinned_original_snapshot_automatic_transform_results_are_not_shown"));
        lines.emplace_back("");
        lines.insert(lines.end(), packet_description.begin(), packet_description.end());

        return lines;
    }

    const auto* entity = selected_entity();

    if (history_id && !technical_details) {
        if (const auto* event = selected_event()) {
            lines.push_back(community_messages().text("tui.entities.sequence_2", {{"event_label_event", event_label(*event)}, {"event_sequence", to_string(event->sequence)}, {"event_elapsed_us", elapsed(event->elapsed_us)}}));
            lines.push_back(community_messages().text("tui.entities.entity_lifetime", {{"event_id", to_string(event->id)}, {"event_generation", to_string(event->generation)}, {"event_state", string(entity_state_name(event->state))}}));
            lines.push_back(community_messages().text("tui.entities.name_at_event_2", {{"not_observed", event->name.value_or(community_messages().text("tui.entities.not_observed_2"))}}));
            lines.push_back(community_messages().text("tui.entities.type_at_event_2", {{"not_observed", event->type_name.value_or(community_messages().text("tui.entities.not_observed_2"))}}));
            lines.push_back(event_summary(*event));

            if (
                event->action != "position" &&
                event->action != "first_position" &&
                event->action != "spawn" &&
                event->position
            ) {
                lines.push_back((!event->position_issue.empty() ? community_messages().text("tui.entities.xyz_at_event_stale", {{"event_position", compact_position(*event->position)}}) : community_messages().text("tui.entities.xyz_at_event_2", {{"event_position", compact_position(*event->position)}})));
            }

            lines.emplace_back("");
            lines.push_back(string(event->direction == PacketDirection::ClientToServer ? community_messages().text("tui.entities.client_to_server") : community_messages().text("tui.entities.server_to_client")) + event->packet_name);

            if (event->action == "partial_reference") {
                lines.emplace_back(community_messages().text("tui.entities.entity_id_validated_packet_body_remains_undecoded"));
            }

            if (!entity) {
                lines.emplace_back(community_messages().text("tui.entities.lifetime_metadata_was_evicted_this_event_retains_its_observed"));
            }
        } else {
            lines.emplace_back(community_messages().text("tui.entities.no_retained_packet_events_for_this_lifetime"));
        }

        return lines;
    }

    if (entity && !history_id) {
        lines.push_back((entity->type_id ? community_messages().text("tui.entities.type_2", {{"entity_type_label_entity", entity_type_label(*entity)}, {"entity_type_id", to_string(*entity->type_id)}}) : community_messages().text("tui.entities.type_3", {{"entity_type_label_entity", entity_type_label(*entity)}})));

        if (!access.aliases_file.empty()) {
            const auto label = alias(*entity);
            lines.push_back(community_messages().text("tui.entities.local_alias_r_rename_clear", {{"value_or_none", label.value_or(community_messages().text("tui.entities.none"))}}));

            if (server && technical_details) {
                lines.push_back(community_messages().text("tui.entities.alias_scope_observed_uuid", {{"value_or_unknown", entity_alias_server_key(*server).value_or(community_messages().text("tui.entities.unknown_2"))}}));
            }
        }

        lines.push_back(community_messages().text("tui.entities.entity_id_lifetime", {{"entity_id", to_string(entity->id)}, {"entity_generation", to_string(entity->generation)}}));
        lines.push_back((entity->local_player ? community_messages().text("tui.entities.state_local_player", {{"entity_state", string(entity_state_name(entity->state))}}) : community_messages().text("tui.entities.state_2", {{"entity_state", string(entity_state_name(entity->state))}})));

        if (technical_details) {
            lines.push_back(community_messages().text("tui.entities.world_epoch", {{"entity_world", to_string(entity->world)}}));
        }

        if (entity->name || technical_details) {
            lines.push_back(community_messages().text("tui.entities.name", {{"not_observed", entity->name.value_or(community_messages().text("tui.entities.not_observed_3"))}}));
        }

        const auto release = session && access.reference_release ? access.reference_release(*session) : std::string{};

        if (const auto geometry = release.empty() ? std::nullopt : observed_entity_geometry(*entity, release)) {
            ostringstream dimensions;
            dimensions << geometry->width << " × " << geometry->height;
            lines.push_back(community_messages().text("tui.entities.entity_bounds", {{"dimensions", dimensions.str()}}));

            if (technical_details) {
                lines.push_back(geometry->evidence);
            }
        }

        if (!technical_details) {
            if (
                entity->type_name &&
                is_dropped_item_type(entity->protocol, *entity->type_name) &&
                !entity->observations.contains("Metadata: item")
            ) {
                lines.emplace_back(community_messages().text("tui.entities.dropped_item_not_observed"));
            }

            if (entity->position) {
                const bool stale = closed_lifetime(entity->state) || !entity->position_issue.empty();
                lines.push_back((stale ? (paused ? community_messages().text("tui.entities.xyz_stale_snapshot", {{"entity_position", compact_position(*entity->position)}}) : community_messages().text("tui.entities.xyz_stale", {{"entity_position", compact_position(*entity->position)}})) : (paused ? community_messages().text("tui.entities.xyz_snapshot", {{"entity_position", compact_position(*entity->position)}}) : community_messages().text("tui.entities.xyz_4", {{"entity_position", compact_position(*entity->position)}}))));
            } else {
                lines.push_back(community_messages().text("tui.entities.position_not_observed_2"));
            }

            if (!entity->position_issue.empty()) {
                lines.push_back(community_messages().text("tui.entities.position_evidence_gap", {{"entity_position_issue", entity->position_issue}}));
            }

            const auto range = distance(*entity);
            if (range) {
                ostringstream location;
                location << std::fixed << std::setprecision(1) << *range;
                const auto distance_key = paused ? "tui.entities.distance_snapshot" : "tui.entities.distance_observed";
                lines.push_back(community_messages().text(distance_key, {{"distance", location.str()}}));
            } else {
                lines.push_back(community_messages().text("tui.entities.distance_unavailable"));
            }

            const bool current_world = entity->state == EntityState::Spawned ||
                entity->state == EntityState::ReferenceOnly ||
                (entities.local_player && entities.local_player->world == entity->world);
            lines.push_back((!current_world || entities.dimension.empty() ? community_messages().text("tui.entities.dimension_not_observed_for_this_lifetime") : community_messages().text("tui.entities.dimension", {{"state", entities.dimension}})));
            overview_observations(lines, *entity, paused);

            if (!entity->observation_gaps.empty() || entity->omitted_observations) {
                lines.push_back(community_messages().text("tui.entities.observed_state_partial_coverage"));
            }

            if (entity->state == EntityState::ReferenceOnly) {
                lines.emplace_back(community_messages().text("tui.entities.no_spawn_observed_identity_may_be_unknown"));
            }

            return lines;
        }

        position_lines(lines, entity->position, entity->position_issue, entity->state, paused);
        lines.push_back(community_messages().text("tui.entities.uuid", {{"value_or_unknown", entity->uuid.value_or(community_messages().text("tui.entities.unknown_2"))}}));
        lines.push_back(community_messages().text("tui.entities.first_sequence_last", {{"entity_first_sequence", to_string(entity->first_sequence)}, {"entity_last_sequence", to_string(entity->last_sequence)}}));

        if (entity->name) {
            lines.push_back(community_messages().text("tui.entities.name_evidence_sequence", {{"entity_name_source", entity->name_source}, {"entity_name_sequence", to_string(entity->name_sequence)}}));
        }

        if (!entity->type_source.empty()) {
            lines.push_back( community_messages().text("tui.entities.type_evidence_sequence_protocol", {{"entity_type_source", entity->type_source}, {"entity_type_sequence", to_string(entity->type_sequence)}, {"entity_protocol", to_string(entity->protocol)}}));
        }

        observation_lines(lines, *entity, paused);

        if (entity->state == EntityState::ReferenceOnly) {
            lines.push_back(community_messages().text("tui.entities.no_spawn_observed_identity_may_be_unknown"));
        }
    } else if (history_id && !entity) {
        lines.push_back(community_messages().text("tui.entities.lifetime_metadata_was_evicted_remaining_events_retain_their_identity"));
    } else if (!history_id) {
        lines.push_back(community_messages().text("tui.entities.no_retained_lifetimes_match_filters_type_name_uuid_or"));
    }

    if (const auto* event = selected_event()) {
        lines.emplace_back("");
        lines.push_back(community_messages().text("tui.entities.sequence_3", {{"event_sequence", to_string(event->sequence)}, {"event_elapsed_us", elapsed(event->elapsed_us)}}));
        lines.push_back( string(event->direction == PacketDirection::ClientToServer ? "c2s" : "s2c") + " " + packet_id(event->packet_id) + " " + event->packet_name);
        lines.push_back(community_messages().text("tui.entities.action_lifetime_world", {{"event_action", event->action}, {"event_generation", to_string(event->generation)}, {"event_world", to_string(event->world)}}));
        lines.push_back(community_messages().text("tui.entities.name_at_event", {{"value_or_unknown", event->name.value_or(community_messages().text("tui.entities.unknown_2"))}}));
        lines.push_back(community_messages().text("tui.entities.uuid_at_event", {{"value_or_unknown", event->uuid.value_or(community_messages().text("tui.entities.unknown_2"))}}));
        lines.push_back(community_messages().text("tui.entities.type_at_event", {{"value_or_unknown", event->type_name.value_or(community_messages().text("tui.entities.unknown_2"))}}));
        position_lines(lines, event->position, event->position_issue, event->state, true);

        if (!event->detail.empty()) {
            lines.push_back(community_messages().text("tui.entities.observed_fields", {{"event_detail", event->detail}}));
        }

        if (event->action == "partial_reference") {
            lines.push_back(community_messages().text("tui.entities.validated_entity_id_prefix_only_packet_body_remains_undecoded"));
        }
    } else if (history_id) {
        lines.push_back(community_messages().text("tui.entities.no_retained_packet_events_for_this_lifetime"));
    }

    return lines;
}

string TuiEntities::entity_label(const EntityRecord& entity) {
    if (entity.name) {
        return *entity.name + (entity.type_name ? " (" + entity_type_label(entity) + ')' : "");
    }

    for (const auto& [key, observation] : entity.observations) {
        if (observation.meaning && observation.meaning->primary_identity) {
            return observation.meaning->value + (observation.stale ? community_messages().text("tui.entities.stale") : "") + " (" + entity_type_label(entity) + ')';
        }
    }

    return entity_type_label(entity);
}

string TuiEntities::entity_type_label(const EntityRecord& entity) {
    if (!entity.type_name) {
        return entity.type_id ? community_messages().text("tui.entities.unidentified_type", {{"entity_type_id", to_string(*entity.type_id)}}) : community_messages().text("tui.entities.type_not_observed");
    }

    string label = *entity.type_name;
    bool capitalize = true;

    for (auto& character : label) {
        if (character == '_') {
            character = ' ';
            capitalize = true;
        } else {
            if (capitalize && character >= 'a' && character <= 'z') {
                character -= 'a' - 'A';
            }

            capitalize = false;
        }
    }

    return label;
}

}
