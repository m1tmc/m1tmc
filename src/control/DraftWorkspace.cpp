#include "control/DraftWorkspace.hpp"
#include <algorithm>

namespace m1tmc {

void track_draft_send(std::deque<DraftSendStatus>& sends, const PlayPacketEvent& event) {
    if (event.delivery) {
        const auto found = std::find_if(sends.begin(), sends.end(), [&event](const auto& send) { return send.sequence == event.delivery->send_sequence; });
        if (found != sends.end() && !found->written.has_value()) {
            found->written = event.delivery->written;
            found->error = event.delivery->error.substr(0, 512);
        }
    } else if (event.injected && event.draft_id) {
        if (sends.size() == 64) sends.pop_front();
        sends.push_back({event.sequence, *event.draft_id, std::nullopt, {}});
    }
}

}
