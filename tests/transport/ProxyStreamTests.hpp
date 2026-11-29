// SPDX-License-Identifier: MPL-2.0

#pragma once

namespace m1tmc::test::stream {

void test_encrypted_campaign();
void test_encrypted_stream_and_interception();
void test_script_replacement_callback_binding();
void test_observer_stop_during_hold(bool stop_on_decision);
void test_observer_stop_during_injection();
void test_observer_stop_during_release();
void test_nested_injection_order();

}
