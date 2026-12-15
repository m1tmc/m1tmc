// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiTests.hpp"
#include "TestSupport.hpp"

#include <string_view>

using namespace m1tmc::test::tui;
using std::string_view;

int main(int count, char** arguments) {
    return m1tmc::test::run([&] {
        if (count == 2) {
            run_terminal_fixture(string_view(arguments[1]) == "--terminal-disconnect", string_view(arguments[1]) == "--terminal-packet-json", string_view(arguments[1]) == "--terminal-mutations", string_view(arguments[1]) == "--terminal-bytes");
        } else {
            test_script_editing_and_run_feedback();
            test_script_workspace();
            test_script_page_navigation();
            test_model();
            test_live_snapshot_retention();
            test_packet_empty_states();
            test_repeater();
            test_repeater_send_feedback();
            test_repeater_availability_and_neighbor();
            test_repeater_reviewed_payload_guards();
            test_analysis_filters_and_bookmarks();
            test_packet_status_and_pane_layout();
            test_log_filters_and_concurrent_retention();
            test_operational_status_ownership();
            test_log_view();
            test_log_selection_and_severity();
            test_exclusions();
            test_packet_type_views();
            test_byte_inspector();
            test_semantic_byte_inspector();
            test_draft_byte_inspector();
            test_packed_byte_edits();
            test_direct_hex_grid();
            test_raw_byte_edits();
            test_structured_inspection_view();
            test_typed_repeater_edit();
            test_rejected_unchanged_edits();
            test_document_repeater();
            test_document_unicode_display();
            test_document_selection();
            test_packet_json_repeater();
            test_nested_document_repeater();
        }
        return 0;
    });
}
