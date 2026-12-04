// SPDX-License-Identifier: MPL-2.0

#include "TestSupport.hpp"
#include "protocol/BlockState.hpp"

#include <atomic>
#include <barrier>
#include <iostream>
#include <thread>
#include <vector>

namespace {

using m1tmc::test::require;

void check_publication() {
    require(!m1tmc::available_block_states(), "Retrieval must not initialize the block-state catalog.");

    constexpr int reader_count = 4;
    constexpr int publisher_count = 2;
    std::barrier start(reader_count + publisher_count);
    std::barrier replacement(reader_count + publisher_count);
    std::atomic<bool> valid{true};
    std::vector<std::shared_ptr<const m1tmc::BlockStateMapping>> snapshots(reader_count + publisher_count);
    std::vector<std::thread> workers;

    for (int reader = 0; reader < reader_count; ++reader) {
        workers.emplace_back([&, reader] {
            start.arrive_and_wait();

            auto snapshot = m1tmc::available_block_states();

            while (!snapshot) {
                std::this_thread::yield();
                snapshot = m1tmc::available_block_states();
            }

            snapshots[reader] = snapshot;

            replacement.arrive_and_wait();

            for (int iteration = 0; iteration < 4000; ++iteration) {
                const auto current = m1tmc::available_block_states();
                const auto* identity = current ? current->find(772, 4338) : nullptr;

                if (!identity || identity->name != "minecraft:diamond_ore" || current != snapshot) {
                    valid = false;
                }
            }
        });
    }

    for (int publisher = 0; publisher < publisher_count; ++publisher) {
        workers.emplace_back([&, publisher] {
            start.arrive_and_wait();

            auto snapshot = m1tmc::builtin_block_states();
            snapshots[reader_count + publisher] = snapshot;

            replacement.arrive_and_wait();

            for (int iteration = 0; iteration < 4000; ++iteration) {
                if (m1tmc::builtin_block_states() != snapshot || !snapshot) {
                    valid = false;
                }
            }
        });
    }

    for (auto& worker : workers) {
        worker.join();
    }

    require(valid, "Concurrent initialization, retrieval and replacement must publish one complete immutable built-in mapping.");

    auto retained = snapshots.front();
    const auto* identity = retained->find(772, 4338);

    require(identity && identity->name == "minecraft:diamond_ore", "A reader must retain a valid state identity after the publishing threads exit.");

    for (const auto& snapshot : snapshots) {
        require(snapshot == retained, "Every concurrent caller must share the same built-in catalog storage.");
    }

    snapshots.clear();

    for (int iteration = 0; iteration < 100; ++iteration) {
        require(m1tmc::builtin_block_states() == retained, "Repeated publication must preserve retained snapshot ownership.");
    }

    require(retained->find(772, 4338) == identity && identity->name == "minecraft:diamond_ore", "Replacing the published reference must not invalidate an existing snapshot or its state pointers.");
    require(m1tmc::available_block_states() == retained, "The final publication must remain available after temporary owners are released.");
}

}

int main() {
    try {
        check_publication();

        std::cout << "PASS: concurrent block-state publication and snapshot lifetime\n";

        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';

        return 1;
    }
}
