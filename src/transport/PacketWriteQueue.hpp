#pragma once

#include <boost/system/error_code.hpp>

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace m1tmc {

struct PendingPacketWrite {
    std::vector<std::byte> data;
    std::function<void(const boost::system::error_code&, std::size_t)> completion;
};

class PacketWriteQueue {
public:
    bool can_push(std::size_t size) const {
        return entries.size() < 128 && size <= 64 * 1024 * 1024 - queued_bytes;
    }

    bool push(std::shared_ptr<PendingPacketWrite> write) {
        if (!write || !can_push(write->data.size())) {
            return false;
        }
        queued_bytes += write->data.size();
        entries.push_back(std::move(write));
        return true;
    }

    std::shared_ptr<PendingPacketWrite> begin() {
        if (active || entries.empty()) {
            return {};
        }
        active = true;
        return entries.front();
    }

    void complete() {
        if (!active || entries.empty()) {
            return;
        }
        queued_bytes -= entries.front()->data.size();
        entries.pop_front();
        active = false;
    }

    void cancel(const boost::system::error_code& error) {
        std::deque<std::shared_ptr<PendingPacketWrite>> cancelled;
        cancelled.swap(entries);
        queued_bytes = 0;
        active = false;
        for (const auto& write : cancelled) {
            if (write->completion) write->completion(error, 0);
        }
    }

    void clear() {
        entries.clear();
        queued_bytes = 0;
        active = false;
    }

private:
    std::deque<std::shared_ptr<PendingPacketWrite>> entries;
    std::size_t queued_bytes = 0;
    bool active = false;
};

}
