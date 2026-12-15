// SPDX-License-Identifier: MPL-2.0

#pragma once

namespace m1tmc::test::tui {

void test_script_editing_and_run_feedback();
void test_script_workspace();
void test_script_page_navigation();
void test_model();
void test_live_snapshot_retention();
void test_packet_empty_states();
void test_repeater();
void test_repeater_send_feedback();
void test_repeater_availability_and_neighbor();
void test_repeater_reviewed_payload_guards();
void test_analysis_filters_and_bookmarks();
void test_packet_status_and_pane_layout();
void test_log_filters_and_concurrent_retention();
void test_operational_status_ownership();
void test_log_view();
void test_log_selection_and_severity();
void test_exclusions();
void test_packet_type_views();
void test_byte_inspector();
void test_semantic_byte_inspector();
void test_draft_byte_inspector();
void test_packed_byte_edits();
void test_direct_hex_grid();
void test_raw_byte_edits();
void test_structured_inspection_view();
void test_typed_repeater_edit();
void test_rejected_unchanged_edits();
void test_document_repeater();
void test_document_unicode_display();
void test_document_selection();
void test_packet_json_repeater();
void test_nested_document_repeater();
void run_terminal_fixture(bool disconnect, bool packet_json, bool packet_testing, bool byte_preview = false);

}
