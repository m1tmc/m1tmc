// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiWorkspace.hpp"

#include "ui/localization/Localization.hpp"

#include <algorithm>

namespace m1tmc {

using std::string;
using std::vector;

vector<string> TuiWorkspace::help_lines() const {
    const auto reference = help_reference(help_section != 2);

    if (help_section == 2) {
        return reference;
    }

    vector<string> lines;

    if (help_section == 0) {
        lines = {
            community_messages().text("tui.help.arrows_select_enter_opens_esc_or_returns_to_your"),
            community_messages().text("tui.help.click_selects_double_click_opens_wheel_scrolls"),
            community_messages().text("tui.help.shift_tab_focuses_actions_tab_cycles_them_enter_activates"),
            community_messages().text("tui.help.right_click_a_row_or_shift_f10_opens_its"),
            "",
            community_messages().text("tui.help.current_workflow")
        };
    } else {
        lines = {community_messages().text("tui.help.current_workflow"), ""};
    }

    const size_t beginning = 0;
    const size_t end = reference.size();

    const size_t count = help_section == 0 ? std::min(size_t{4}, end - beginning) : end - beginning;
    lines.insert(lines.end(), reference.begin() + beginning, reference.begin() + beginning + count);

    if (help_section == 0) {
        lines.push_back("");
        lines.push_back(community_messages().text("tui.help.2_workflow_more_controls_3_reference_shortcuts_and_technical"));
    }

    return lines;
}

vector<string> TuiWorkspace::help_reference(bool workflow_only) const {
    vector<string> lines;

    if (packet_testing.visible && !byte_inspector_visible()) {
        lines.insert(lines.end(), {
            community_messages().text("tui.help.packet_experiments"),
            community_messages().text("tui.help.m_in_repeater_prepares_an_experiment_from_the_current"),
            community_messages().text("tui.help.1_2_3_field_values_supported_boundaries_or_advanced"),
            community_messages().text("tui.help.enter_edits_a_setting_g_generates_variants_without_sending"),
            community_messages().text("tui.help.n_configure_variants_s_current_case_all_cases_or"),
            community_messages().text("tui.help.r_execution_settings_c_review_then_enter_explicitly_starts"),
            community_messages().text("tui.help.delay_paces_confirmed_writes_observation_follows_each_confirmed_write"),
            community_messages().text("tui.help.x_or_leaving_an_owned_active_experiment_stops_future"),
            community_messages().text("tui.help.socket_written_does_not_mean_minecraft_accepted_the_action"),
            community_messages().text("tui.help.v_subsequent_traffic_o_original_bytes_u_candidate_bytes"),
            community_messages().text("tui.help.e_save_results_f7_historical_results_and_comparisons_read"),
            community_messages().text("tui.help.advanced_g_recipe_t_timing_r_textual_run_p"),
            community_messages().text("tui.help.d_copy_a_valid_variant_to_an_unsent_draft"),
            community_messages().text("tui.help.exports_edits_generation_and_loading_settings_do_not_execute"),
            community_messages().text("tui.help.preview_limits_64_cases_4_kib_source_variant_payload"),
            community_messages().text("tui.help.raw_layout_is_partial_or_unknown_decoding_invalid_cases"),
            community_messages().text("tui.help.recipes_field_slotid_0_1_8_9_field_x"),
            community_messages().text("tui.help.values_may_use_json_quotes_including_commas_within_one"),
            community_messages().text("tui.help.settings_and_recipe_errors_retain_your_input_arrows_home")
        });
    } else if (byte_inspector_visible()) {
        lines.insert(lines.end(), {
            community_messages().text("tui.help.byte_inspector"),
            community_messages().text("tui.help.arrows_hjkl_move_length_f_byte_field_selection"),
            community_messages().text("tui.help.wheel_or_scrollbar_browse_without_changing_the_selected_byte"),
            community_messages().text("tui.help.drag_the_pane_divider_to_resize_bytes_and_field"),
            community_messages().text("tui.help.highlighted_hex_digits_and_ascii_cells_identify_the_selected"),
            community_messages().text("tui.help.n_p_overlapping_fields_0_start_end_pgup_pgdn"),
            community_messages().text("tui.help.xx_full_bytes_shared_packed_bits_masks_shows_ownership_2", {{"packed_bits", "{xx}"}}),
            community_messages().text("tui.help.i_numeric_candidates_t_candidate_endian_not_protocol_endian"),
            community_messages().text("tui.help.drafts_held_packets_e_edits_bytes_in_the_hex"),
            community_messages().text("tui.help.hex_digits_overwrite_nibbles_arrows_click_move_the_cursor"),
            community_messages().text("tui.help.insert_toggles_insertion_delete_removes_selected_bytes"),
            community_messages().text("tui.help.enter_ctrl_s_apply_locally_esc_cancels_ctrl_r"),
            community_messages().text("tui.help.hex_paste_must_fit_overwrite_range_ctrl_u_clears"),
            community_messages().text("tui.help.e_advanced_range_replacement_field_mode_preserves_packed_bits"),
            community_messages().text("tui.help.field_edits_preserve_neighboring_bits_raw_edits_may_change"),
            community_messages().text("tui.help.u_or_esc_returns_to_the_source_view")
        });
    } else {
        switch (page) {
            case Page::Packets:
                lines.insert(lines.end(), {
                    community_messages().text("tui.help.arrows_j_k_select_a_packet_space_follows_live"),
                    community_messages().text("tui.help.pausing_the_view_never_pauses_forwarding_or_file_capture"),
                    community_messages().text("tui.help.u_inspect_bytes_and_fields_n_create_an_unsent"),
                    community_messages().text("tui.help.ctrl_f_display_filters_name_f_id_d_direction"),
                    community_messages().text("tui.help.z_size_min_max_blank_clears_one_filter_a"),
                    community_messages().text("tui.help.filters_combine_and_affect_only_this_list_not_traffic"),
                    community_messages().text("tui.help.c2s_client_to_server_s2c_server_to_client_injected"),
                    community_messages().text("tui.help.tab_chooses_another_active_connection_when_several_are_available"),
                    community_messages().text("tui.help.b_pin_unpin_this_packet_b_pinned_packets_all"),
                    community_messages().text("tui.help.pins_survive_history_eviction_but_expire_with_their_connection"),
                    community_messages().text("tui.help.f8_connection_retention_and_file_capture_status"),
                    "",
                    community_messages().text("tui.help.packet_views_1_live_2_hidden_types_3_watchlist"),
                    community_messages().text("tui.help.h_hides_a_play_type_from_live_hidden_r"),
                    community_messages().text("tui.help.x_edits_hidden_ids_e_g_s2c_0x26_c2s"),
                    community_messages().text("tui.help.w_watches_a_play_type_w_edits_the_watchlist"),
                    community_messages().text("tui.help.watchlist_enter_opens_the_type_s_traffic_esc_returns"),
                    community_messages().text("tui.help.watched_traffic_ignores_live_filters_and_hidden_types"),
                    community_messages().text("tui.help.type_rules_are_shared_across_connections_and_are_not"),
                    "",
                    community_messages().text("tui.help.catalog_searches_names_hex_ids_s_state_d_direction"),
                    community_messages().text("tui.help.p_selects_a_protocol_p_follows_the_chosen_connection"),
                    community_messages().text("tui.help.n_copies_a_retained_example_t_creates_a_supported"),
                    community_messages().text("tui.help.review_template_defaults_before_sending_unknown_layouts_stay_raw"),
                    community_messages().text("tui.help.catalog_includes_bundled_play_names_and_a_subset_of")
                });
                break;
            case Page::Repeater:
                lines.insert(lines.end(), {
                    community_messages().text("tui.help.repeater_edit_a_local_snapshot_then_explicitly_send_it"),
                    community_messages().text("tui.help.s_then_enter_review_and_send_the_draft_once"),
                    community_messages().text("tui.help.f1_packets_select_a_packet_then_n_creates_a"),
                    community_messages().text("tui.help.arrows_j_k_draft_enter_fields_details_u_bytes"),
                    community_messages().text("tui.help.e_choose_a_field_enter_edit_its_value_e"),
                    community_messages().text("tui.help.field_values_enter_text_without_quotes_choose_true_false"),
                    community_messages().text("tui.help.documents_arrows_home_end_delete_enter_newline_ctrl_s"),
                    community_messages().text("tui.help.ctrl_u_clears_ctrl_r_restores_esc_cancels_document"),
                    community_messages().text("tui.help.c_compare_r_reset_x_delete_m_packet_experiments"),
                    community_messages().text("tui.help.original_matches_source_bytes_edited_has_local_payload_changes"),
                    community_messages().text("tui.help.queued_written_reports_transport_progress_not_minecraft_acceptance"),
                    community_messages().text("tui.help.drafts_expire_with_their_session_f1_then_n_creates")
                });
                break;
            case Page::Intercept:
                lines.insert(lines.end(), {
                    community_messages().text("tui.help.one_shot_interception"),
                    community_messages().text("tui.help.arrows_prepare_a_play_packet_target_selection_never_arms"),
                    community_messages().text("tui.help.search_name_or_hex_id_d_direction_filter_c"),
                    community_messages().text("tui.help.enter_reviews_the_target_enter_again_arms_once_r"),
                    community_messages().text("tui.help.p_hold_selected_packet_only_preserve_packet_order_h"),
                    community_messages().text("tui.help.selected_only_lets_later_packets_continue_release_may_arrive"),
                    community_messages().text("tui.help.r_settings_existing_manual_rules_default_to_preserving_order"),
                    community_messages().text("tui.help.a_manual_rule_e_g_c2s_0x34_unlimited_or"),
                    community_messages().text("tui.help.enter_arms_matching_uses_the_original_outgoing_packet"),
                    community_messages().text("tui.help.f_d_forward_drop_held_head_then_enter_to"),
                    community_messages().text("tui.help.held_arrows_click_select_fields_enter_edits_the_current"),
                    community_messages().text("tui.help.e_e_hex_manual_expression_c_compare_r_reset"),
                    community_messages().text("tui.help.saving_an_edit_stays_local_f_then_enter_forwards"),
                    community_messages().text("tui.help.x_then_enter_disables_and_releases_original_buffered_traffic"),
                    community_messages().text("tui.help.preserve_order_buffers_later_packets_in_the_held_direction"),
                    community_messages().text("tui.help.timed_expiry_overflow_or_disable_forwards_originals_and_discards"),
                    community_messages().text("tui.help.esc_changes_the_ui_only_an_armed_rule_or")
                });
                break;
            case Page::Scripts:
                lines.insert(lines.end(), {
                    community_messages().text("tui.help.saved_scripts"),
                    community_messages().text("tui.help.first_line_protocol_number_older_scripts_default_to_772"),
                    community_messages().text("tui.help.n_new_e_edit_f_files_enter_load_t"),
                    community_messages().text("tui.help.files_click_selects_double_click_opens_without_running"),
                    community_messages().text("tui.help.editor_click_places_the_blinking_caret_shift_drag_selects"),
                    community_messages().text("tui.help.ctrl_e_finish_editing_ctrl_s_save_and_keep"),
                    community_messages().text("tui.help.ctrl_g_or_r_outside_editing_save_and_run"),
                    community_messages().text("tui.help.syntax_and_readiness_follow_the_current_buffer_and_selected"),
                    community_messages().text("tui.help.l_reload_the_file_after_saving_discarding_edits_d"),
                    community_messages().text("tui.help.g_jump_to_a_current_buffer_error_y_copy"),
                    community_messages().text("tui.help.r_run_the_saved_buffer_on_the_selected_session"),
                    community_messages().text("tui.help.x_stop_future_script_steps_the_runner_is_shared"),
                    community_messages().text("tui.help.tab_next_active_connection_d_discard_unsaved_changes_confirm"),
                    community_messages().text("tui.help.esc_leaves_editing_a_second_esc_returns_to_packets"),
                    community_messages().text("tui.help.the_unsaved_buffer_is_retained_leaving_the_tab_does"),
                    community_messages().text("tui.help.run_feedback_identifies_the_submitted_snapshot_even_if_the"),
                    community_messages().text("tui.help.a_running_script_must_be_stopped_before_starting_another")
                });
                break;
            case Page::Entities:
                lines.insert(lines.end(), {
                    community_messages().text("tui.help.entity_research"),
                    community_messages().text("tui.help.enter_timeline_then_original_packet_u_bytes_n_draft"),
                    community_messages().text("tui.help.click_arrows_select_while_observation_stays_live_space_pauses"),
                    community_messages().text("tui.help.nearest_entities_appear_first_i_t_d_choose_id"),
                    community_messages().text("tui.help.alias_type_name_uuid_exact_numeric_id_type_zombie"),
                    community_messages().text("tui.help.type_names_use_this_session_s_protocol_registry_unknown"),
                    community_messages().text("tui.help.xyz_is_last_observed_with_server_client_source_and"),
                    community_messages().text("tui.help.relative_moves_need_an_absolute_baseline_unreadable_moves_mark"),
                    community_messages().text("tui.help.xyz_describes_original_traffic_edits_and_client_interpolation_may"),
                    community_messages().text("tui.help.overview_groups_contents_vitals_appearance_state_relationships_and_equipment"),
                    community_messages().text("tui.help.dropped_items_show_the_observed_stack_unknown_meanings_retain"),
                    community_messages().text("tui.help.variants_use_versioned_definitions_or_received_registry_names_unknown"),
                    community_messages().text("tui.help.m_technical_details_with_metadata_indices_types_raw_values"),
                    community_messages().text("tui.help.food_saturation_come_from_your_player_s_vitals_packet"),
                    community_messages().text("tui.help.r_save_a_local_alias_ctrl_u_then_enter"),
                    community_messages().text("tui.help.aliases_match_configured_upstream_host_port_observed_uuid_across"),
                    community_messages().text("tui.help.local_aliases_do_not_rename_packets_server_names_or"),
                    community_messages().text("tui.help.unobserved_slots_stay_unknown_empty_means_an_explicit_empty"),
                    community_messages().text("tui.help.effect_durations_are_values_at_receipt_not_a_live"),
                    community_messages().text("tui.help.timeline_shows_values_at_that_event_enter_opens_its"),
                    community_messages().text("tui.help.removed_reused_ids_and_world_resets_close_lifetimes_no"),
                    community_messages().text("tui.help.a_open_all_lifetimes_x_clear_lifetime_details", {{"details_keys", "{ }"}}),
                    community_messages().text("tui.help.b_previous_entity_view_tab_active_connection_space_live"),
                    community_messages().text("tui.help.identity_comes_from_received_originals_injected_sends_are_excluded")
                });
                break;
            case Page::Server:
                lines.insert(lines.end(), {
                    community_messages().text("tui.help.passive_server_research"),
                    community_messages().text("tui.help.no_probes_are_sent_evidence_stays_scoped_to_its"),
                    community_messages().text("tui.help.1_all_findings_2_observed_traffic_3_server_claims"),
                    community_messages().text("tui.help.4_inferences_5_conflicts_category_and_text_filters_combine"),
                    community_messages().text("tui.help.observed_means_received_bytes_claims_are_server_self_reports"),
                    community_messages().text("tui.help.inferences_are_candidates_low_is_a_weak_hint_medium"),
                    community_messages().text("tui.help.neither_confidence_level_verifies_installation_or_gives_a_probability"),
                    community_messages().text("tui.help.enter_expands_groups_opens_supporting_evidence_then_the_original"),
                    community_messages().text("tui.help.m_technical_details_y_copy_exact_values_and_provenance"),
                    community_messages().text("tui.help.u_byte_inspector_b_previous_view_details_filter"),
                    community_messages().text("tui.help.tab_retained_connection_or_before_after_during_comparison"),
                    community_messages().text("tui.help.e_all_evidence_a_all_sessions_space_live_pause"),
                    community_messages().text("tui.help.s_export_scope_o_open_saved_c_compare_l"),
                    community_messages().text("tui.help.export_compare_use_all_evidence_in_the_session_scope"),
                    community_messages().text("tui.help.recorded_connections_include_closed_observations_live_packet_tools_stay"),
                    community_messages().text("tui.help.confidence_measures_inference_a_channel_alone_does_not_prove"),
                    community_messages().text("tui.help.not_observed_in_a_sample_does_not_prove_absence")
                });
                break;
            case Page::TestResults:
                lines.insert(lines.end(), {
                    community_messages().text("tui.help.saved_experiment_results"),
                    community_messages().text("tui.help.enter_open_file_o_open_path_d_directory_l"),
                    community_messages().text("tui.help.files_click_previews_double_click_opens_filename_filter_x"),
                    community_messages().text("tui.help.generated_filenames_show_saved_dates_i_exposes_exact_filenames"),
                    community_messages().text("tui.help.saved_variants_settings_and_execution_results_keep_their_distinct"),
                    community_messages().text("tui.help.b_pin_the_opened_run_as_baseline_open_another"),
                    community_messages().text("tui.help.1_cases_2_subsequent_traffic_3_comparison_b_clears"),
                    community_messages().text("tui.help.c_again_return_to_cases_v_responses_u_read"),
                    community_messages().text("tui.help.esc_returns_through_packet_case_and_file_views_before"),
                    community_messages().text("tui.help.j_k_select_or_scroll_details_settings_are_inspectable"),
                    community_messages().text("tui.help.pending_queued_and_unconfirmed_cases_keep_their_saved_status"),
                    community_messages().text("tui.help.different_candidates_or_timing_are_flagged_causation_is_unverified"),
                    community_messages().text("tui.help.opening_or_comparing_saved_files_cannot_send_packets")
                });
                break;
            case Page::Logs:
                lines.insert(lines.end(), {
                    community_messages().text("tui.help.application_logs_includes_all_sessions"),
                    community_messages().text("tui.help.up_k_older_lines_down_j_newer_pgup_pgdn"),
                    community_messages().text("tui.help.space_live_pause_full_selected_line_g_or_esc"),
                    community_messages().text("tui.help.pausing_freezes_this_view_logging_and_forwarding_continue"),
                    community_messages().text("tui.help.the_buffer_keeps_256_completed_lines_up_to_8"),
                    community_messages().text("tui.help.1_all_output_2_warnings_errors_3_errors_search"),
                    community_messages().text("tui.help.y_copy_selected_message_times_are_utc_at_receipt"),
                    community_messages().text("tui.help.only_explicit_error_warn_info_prefixes_supply_severity"),
                    community_messages().text("tui.help.packet_volume_is_set_in_settings_logging_operational_errors")
                });
                break;
            case Page::Status:
                lines.insert(lines.end(), {
                    community_messages().text("tui.help.session_and_capture_status"),
                    community_messages().text("tui.help.summary_listener_minecraft_phase_inspection_and_capture"),
                    community_messages().text("tui.help.1_summary_2_or_d_technical_details_retention_and"),
                    community_messages().text("tui.help.traffic_counts_are_bytes_written_to_sockets_in_this"),
                    community_messages().text("tui.help.relay_only_phases_compression_show_the_last_observation_not"),
                    community_messages().text("tui.help.tab_next_active_connection_arrows_or_pgup_pgdn_scroll"),
                    community_messages().text("tui.help.no_packets_are_sent_by_opening_this_screen")
                });
                break;
        }
    }

    if (workflow_only) {
        lines.push_back("");

        return lines;
    }

    lines.insert(lines.end(), {
        "",
        community_messages().text("tui.help.application_navigation"),
        community_messages().text("tui.help.mouse_click_selects_wheel_scrolls_drag_borders_resizes"),
        community_messages().text("tui.help.right_click_a_row_or_shift_f10_actions_esc"),
        community_messages().text("tui.help.shift_tab_focuses_actions_tab_cycles_enter_activates"),
        community_messages().text("tui.help.copy_details_requests_osc_52_clipboard_support_from_the"),
        community_messages().text("tui.help.copy_terminal_selection_copy_shortcut_shift_drag_in_most"),
        community_messages().text("tui.help.navigation_f1_packets_f2_repeater_f3_intercept_f4_entities"),
        community_messages().text("tui.help.f6_scripts_f7_runs_f8_status_f9_logs_f10"),
        community_messages().text("tui.help.tab_changes_the_live_connection_only_when_a_choice"),
        community_messages().text("tui.help.paste_into_editors_use_the_terminal_paste_command_bracketed"),
        community_messages().text("tui.help.ctrl_c_or_ctrl_d_exits_f12_stops_the"),
        community_messages().text("tui.help.outside_editors_q_stops_to_home_without_home_navigation"),
        community_messages().text("tui.help.ctrl_l_layout_controls_reset_pane_sizes_and_toggle"),
        community_messages().text("tui.help.release_a_divider_to_save_this_view_s_width"),
        community_messages().text("tui.help.esc_keys_workspace_switches_and_terminal_resize_cancel_an"),
        community_messages().text("tui.help.no_color_disables_packet_family_colors_names_and_directions")
    });

    return lines;
}

}
