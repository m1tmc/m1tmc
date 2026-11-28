// SPDX-License-Identifier: MPL-2.0

#include "control/DraftWorkspace.hpp"

namespace m1tmc {

using std::deque;
using std::nullopt;
using std::size_t;

namespace {

constexpr size_t MAXIMUM_TRACKED_SENDS = 64;
constexpr size_t MAXIMUM_ERROR_LENGTH = 512;

}

void track_draft_send(deque<DraftSendStatus>& sends, const PlayPacketEvent& event) {
    if (event.delivery) {
        const PlayPacketDelivery& delivery = *event.delivery;

        for (DraftSendStatus& send : sends) {
            if (send.sequence != delivery.send_sequence) {
                continue;
            }

            if (!send.written.has_value()) {
                send.written = delivery.written;
                send.error = delivery.error.substr(0, MAXIMUM_ERROR_LENGTH);
            }

            return;
        }

        return;
    }

    if (!event.injected || !event.draft_id) {
        return;
    }

    if (sends.size() == MAXIMUM_TRACKED_SENDS) {
        sends.pop_front();
    }

    sends.push_back({event.sequence, *event.draft_id, nullopt, {}});
}

}
