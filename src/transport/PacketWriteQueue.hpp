// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <boost/system/error_code.hpp>

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace m1tmc {

using PacketWriteCompletion = std::function<void(const boost::system::error_code&, std::size_t)>;

struct PendingPacketWrite {
    std::vector<std::byte> data;
    PacketWriteCompletion completion;
    std::chrono::steady_clock::time_point ready_at{};
};

class PacketWriteQueue {
public:
    bool empty() const {
        return entries.empty();
    }

    bool is_writing(const std::shared_ptr<PendingPacketWrite>& write) const {
        return write_in_progress && !entries.empty() && entries.front() == write;
    }

    bool can_push(std::size_t size) const {
        return entries.size() < MAXIMUM_QUEUED_WRITES && size <= MAXIMUM_QUEUED_BYTES - queued_bytes;
    }

    std::size_t bytes() const {
        return queued_bytes;
    }

    std::size_t size() const {
        return entries.size();
    }

    std::chrono::steady_clock::time_point ready_at() const {
        return entries.empty() ? std::chrono::steady_clock::time_point{} : entries.front()->ready_at;
    }

    bool push(std::shared_ptr<PendingPacketWrite> write) {
        if (!write || !can_push(write->data.size())) {
            return false;
        }

        queued_bytes += write->data.size();
        entries.push_back(std::move(write));

        return true;
    }

    void release_waiting() {
        for (const auto& write : entries) {
            write->ready_at = {};
        }
    }

    std::shared_ptr<PendingPacketWrite> begin_write() {
        if (write_in_progress || entries.empty() || entries.front()->ready_at > std::chrono::steady_clock::now()) {
            return {};
        }

        write_in_progress = true;

        return entries.front();
    }

    void complete_write() {
        if (!write_in_progress || entries.empty()) {
            return;
        }

        queued_bytes -= entries.front()->data.size();
        entries.pop_front();
        write_in_progress = false;
    }

    void cancel(const boost::system::error_code& error) {
        std::deque<std::shared_ptr<PendingPacketWrite>> cancelled;

        cancelled.swap(entries);
        queued_bytes = 0;
        write_in_progress = false;

        for (const auto& write : cancelled) {
            if (write->completion) {
                write->completion(error, 0);
            }
        }
    }

    void clear() {
        entries.clear();
        queued_bytes = 0;
        write_in_progress = false;
    }

private:
    static constexpr std::size_t MAXIMUM_QUEUED_WRITES = 128;
    static constexpr std::size_t MAXIMUM_QUEUED_BYTES = 64 * 1024 * 1024;

    std::deque<std::shared_ptr<PendingPacketWrite>> entries;
    std::size_t queued_bytes = 0;
    bool write_in_progress = false;
};

}
